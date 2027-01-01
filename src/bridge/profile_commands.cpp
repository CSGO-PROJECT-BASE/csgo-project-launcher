// ---------------------------------------------------------------------------
// Player profiles: "profile/...", "socials/...", "bonus/status", "player/commend".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "item_json.hpp"
#include "discord_link_calls.hpp"
#include "csgo_project/year_card_files.hpp"

namespace cs {
namespace bridge {

// Registers the commands for a player's own profile and membership.
void register_profile_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    MatchmakingSession& matchmaking = context.matchmaking;
    InventoryPricing& pricing = context.pricing;
    InventoryPriceCache& prices = context.prices;
    ItemImageResolver& images = context.images;
    const HostIdentity& identity = context.identity;
    const auto friendsCache = context.friendsCache;
    const auto profileCache = context.profileCache;
    const auto trade_item_json = make_trade_item_json(pricing, prices, images);
    const auto notify_discord_name = make_notify_discord_name(host);

    // What this account gets on top: staff always, and players holding a
    // Supporter or Supporter+ membership (the host asks the website). Used for the
    // best highlight of a match.
    // ---- Level, XP, Prestige and Case Watch (2 Nov 2026) --------------
    //
    // For the profile page. profile/progress: level, XP and Prestige for any
    // player (yours adds this week's XP, XP Overload and the weekly bonus).
    // profile/watch: your own Case Watch cases and how you have done.
    // Both from the host through InventoryManager::progression_request, the
    // same way the game's GC asks for them.
    // bonus/status (4 Nov 2026): the Play page's bonus bar -- first win of
    // the day, the 7 day streak, welcome back and the party bonus, from the
    // host (src/inventory_bonuses.cpp).
    dispatcher.register_command("bonus/status", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            std::vector<std::string> lines;
            std::string error;
            if (!host.inventory().progression_request("bonus_status", std::string(), lines, error)) {
                responder.fail(error.empty() ? std::string("Bonuses could not be loaded right now.") : error);
                return;
            }
            const auto value = [&lines](const char* key) {
                const std::string prefix = std::string(key) + "=";
                for (const std::string& line : lines) {
                    if (line.rfind(prefix, 0) == 0) {
                        const std::string text = line.substr(prefix.size());
                        return text == "<empty>" ? std::string() : text;
                    }
                }
                return std::string();
            };
            const auto number = [&value](const char* key) {
                return std::strtoll(value(key).c_str(), nullptr, 10);
            };
            json::Value result = json::Value::object();
            result.set("firstWinReady", number("firstWinReady") != 0);
            result.set("streakDays", number("streakDays"));
            result.set("streakTarget", number("streakTarget"));
            result.set("streakPlayedToday", number("streakPlayedToday") != 0);
            result.set("streakDoneToday", number("streakDoneToday") != 0);
            result.set("streakCases", number("streakCases"));
            result.set("welcomeBack", number("welcomeBack") != 0);
            const CurrencyDefinition& currency = display_currency();
            set_money(result, "welcomeBackMoney", number("welcomeBackCents"), currency);
            result.set("partyBonus", number("partyBonus") != 0);
            result.set("dayEndsAt", number("dayEndsAt"));
            json::Value recent = json::Value::array();
            for (const std::string& line : lines) {
                if (line.rfind("recent=", 0) != 0) continue;
                std::vector<std::string> parts;
                std::string part;
                std::istringstream fields(line.substr(7));
                while (std::getline(fields, part, '\t')) parts.push_back(part == "<empty>" ? std::string() : part);
                if (parts.size() < 3) continue;
                json::Value entry = json::Value::object();
                entry.set("kind", parts[0]);
                entry.set("detail", parts[1]);
                entry.set("at", std::strtoll(parts[2].c_str(), nullptr, 10));
                recent.push_back(std::move(entry));
            }
            result.set("recent", std::move(recent));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("profile/progress", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const unsigned long long own = host.inventory().status().steamId64;
            const std::string raw = trim_copy(params["steamId"].as_string());
            const unsigned long long target = raw.empty() ? own : parse_steam_id(raw);
            const bool isOwn = target == 0 || target == own;
            std::vector<std::string> lines;
            std::string error;
            const bool ok = isOwn
                ? host.inventory().progression_request("xp", std::string(), lines, error)
                : host.inventory().progression_request("profile_of", "target=" + std::to_string(target) + "\n",
                                                       lines, error);
            if (!ok) {
                responder.fail(error.empty() ? std::string("Level and XP could not be loaded right now.") : error);
                return;
            }
            const auto value = [&lines](const char* key) {
                const std::string prefix = std::string(key) + "=";
                for (const std::string& line : lines) {
                    if (line.rfind(prefix, 0) == 0) {
                        const std::string text = line.substr(prefix.size());
                        return text == "<empty>" ? std::string() : text;
                    }
                }
                return std::string();
            };
            const auto number = [&value](const char* key) {
                return static_cast<long long>(std::strtoll(value(key).c_str(), nullptr, 10));
            };
            json::Value result = json::Value::object();
            result.set("isOwn", isOwn);
            result.set("level", number("level") > 0 ? number("level") : 1LL);
            result.set("levelXp", number("levelXp"));
            result.set("xpPerLevel", 5000LL);
            result.set("prestige", number("prestige"));
            result.set("medalName", value("medalName"));
            result.set("medalDef", number("medalDef"));
            result.set("streak", number("streak"));
            if (isOwn) {
                result.set("weekXp", number("weekXp"));
                result.set("weekCap", number("weekCap"));
                result.set("overload", value("overload") == "1");
                result.set("bonusLeft", number("bonusLeft"));
                result.set("catchUp", value("catchUp") == "1");
                result.set("watchEligible", value("watchEligible") == "1");
            }
            responder.ok(std::move(result));
        });

    dispatcher.register_command("profile/watch", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            std::vector<std::string> lines;
            std::string error;
            if (!host.inventory().progression_request("watch_history", std::string(), lines, error)) {
                responder.fail(error.empty() ? std::string("Case Watch could not be loaded right now.") : error);
                return;
            }
            const auto value = [&lines](const char* key) {
                const std::string prefix = std::string(key) + "=";
                for (const std::string& line : lines) {
                    if (line.rfind(prefix, 0) == 0) {
                        const std::string text = line.substr(prefix.size());
                        return text == "<empty>" ? std::string() : text;
                    }
                }
                return std::string();
            };
            const auto number = [&value](const char* key) {
                return static_cast<long long>(std::strtoll(value(key).c_str(), nullptr, 10));
            };
            json::Value result = json::Value::object();
            result.set("eligible", value("eligible") == "1");
            result.set("why", value("why"));
            result.set("decided", number("decided"));
            result.set("agreed", number("agreed"));
            result.set("answered", number("answered"));
            result.set("today", number("today"));
            result.set("perDay", number("perDay"));
            result.set("watchXp", number("watchXp"));
            json::Value cases = json::Value::array();
            for (const std::string& line : lines) {
                // C <case> <given at> <answered at> <map> <verdict> <outcome> <agreed> <reward>
                if (line.rfind("C\t", 0) != 0) {
                    continue;
                }
                std::vector<std::string> parts;
                std::size_t start = 2;
                while (true) {
                    const std::size_t tab = line.find('\t', start);
                    parts.push_back(line.substr(start, tab == std::string::npos ? std::string::npos : tab - start));
                    if (tab == std::string::npos) {
                        break;
                    }
                    start = tab + 1;
                }
                if (parts.size() < 8) {
                    continue;
                }
                const auto text = [](const std::string& field) { return field == "<empty>" ? std::string() : field; };
                json::Value row = json::Value::object();
                row.set("caseId", parts[0]);
                row.set("assignedAt", static_cast<long long>(std::strtoll(parts[1].c_str(), nullptr, 10)));
                row.set("answeredAt", static_cast<long long>(std::strtoll(parts[2].c_str(), nullptr, 10)));
                row.set("map", text(parts[3]));
                row.set("verdict", text(parts[4]));
                row.set("outcome", text(parts[5]));
                row.set("agreed", static_cast<long long>(std::strtoll(parts[6].c_str(), nullptr, 10)));
                row.set("reward", parts.size() > 7 ? text(parts[7]) : std::string());
                cases.push_back(std::move(row));
            }
            result.set("cases", std::move(cases));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("profile/perks", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            const auto status = host.inventory().status();
            json::Value result = json::Value::object();
            result.set("staff", status.isAdmin);
            const ClipRule rule = ask_clip_rule(host, status.steamId64);
            result.set("role", rule.member ? rule.role : std::string("player"));
            result.set("supporter", rule.member);
            // 7 Oct 2026: who may make clips, as the owners have it switched
            // ("members", "everyone", "off"), and the answer for this account.
            MemberPerks rules;
            rules.clips = rule.mode;
            result.set("clips", rule.mode);
            result.set("mayClip", member_perks_may_clip(rules, status.isAdmin, rule.member));
            // 19 Nov 2026, free and paid limits. "member" is staff or a
            // membership: what the locks below are lifted for.
            const bool member = status.isAdmin || rule.member;
            result.set("member", member);
            json::Value limits = json::Value::object();
            limits.set("replay", !member && rule.lockReplay);
            limits.set("replayHours", static_cast<long long>(rule.replayHours));
            limits.set("stats", !member && rule.lockStats);
            // 22 Dec 2026: the personal coach is Supporter and above only, so
            // the admin "Full coach for members" switch (lockCoach) no longer
            // decides it.
            limits.set("coach", !member);
            limits.set("freeClips", static_cast<long long>(rule.freeClips));
            result.set("limits", std::move(limits));
            // Clips left today: -1 as many as they like.
            const int clipLimit = clip_limit_for(rule, status.isAdmin);
            long long clipsLeft = clipLimit;
            if (clipLimit > 0) {
                int used = 0;
                std::string countError;
                if (host.inventory().clip_uses_today(used, countError)) {
                    clipsLeft = std::max(0, clipLimit - used);
                }
            }
            result.set("clipsLeft", clipsLeft);
            responder.ok(std::move(result));
        });

    // 19 Nov 2026: the Misc, Socials page. socials/get reads a player's linked
    // social media accounts (yours when no steamId is sent); socials/set saves
    // yours. Both as "site=name;" text, checked by player_socials.hpp.
    dispatcher.register_command("socials/get", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const auto status = host.inventory().status();
            const std::string asked = params.is_object() ? params["steamId"].as_string() : std::string();
            const unsigned long long target =
                asked.empty() ? status.steamId64 : std::strtoull(asked.c_str(), nullptr, 10);
            std::string socials;
            std::string error;
            int broughtIn = -1;
            if (!host.inventory().load_player_socials(target, socials, broughtIn, error)) {
                responder.fail(error.empty() ? "Socials could not be read." : error);
                return;
            }
            json::Value result = json::Value::object();
            json::Value list = json::Value::object();
            each_player_social(socials, [&list](const std::string& site, const std::string& name) {
                list.set(site, name);
            });
            result.set("socials", std::move(list));
            // Creators: how many players used their code. Only the number.
            result.set("broughtIn", broughtIn);
            responder.ok(std::move(result));
        });

    dispatcher.register_command("socials/set", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            std::string text;
            const json::Value& wanted = params["socials"];
            for (const char* const* site = player_social_sites(); *site != nullptr; ++site) {
                const std::string name = trim_copy(wanted[*site].as_string());
                if (!name.empty()) {
                    text += std::string(*site) + "=" + name + ";";
                }
            }
            std::string clean;
            std::string error;
            if (!clean_player_socials(text, clean, error)) {
                responder.fail(error);
                return;
            }
            if (!host.inventory().save_player_socials(clean, error)) {
                responder.fail(error.empty() ? "Your socials could not be saved." : error);
                return;
            }
            json::Value result = json::Value::object();
            json::Value list = json::Value::object();
            each_player_social(clean, [&list](const std::string& site, const std::string& name) {
                list.set(site, name);
            });
            result.set("socials", std::move(list));
            responder.ok(std::move(result));
        });

    // 5 Oct 2026: what colour to show players' names in. For each Steam id:
    // the membership they hold (Supporter, Supporter+) and whether they are
    // staff. The host answers; when it cannot, everyone is an ordinary player.
    dispatcher.register_command("players/flair", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            json::Value result = json::Value::object();
            json::Value players = json::Value::array();
            std::string list;
            std::size_t count = 0;
            for (const json::Value& item : params["steamIds"].items()) {
                const std::string& id = item.as_string();
                const bool digits = !id.empty() && id.size() <= 20 &&
                                    std::all_of(id.begin(), id.end(),
                                                [](unsigned char c) { return std::isdigit(c) != 0; });
                if (!digits || count >= 64) {
                    continue;
                }
                list += (count == 0 ? "" : ",") + id;
                ++count;
            }
            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            if (!base.empty() && count > 0) {
                const HttpResponse response = http_get_url(base + "/v1/stats/perks?steamIds=" + list, 8000);
                std::string parseError;
                const json::Value payload = response.success && response.statusCode == 200
                                                ? json::parse(response.body, parseError)
                                                : json::Value();
                if (parseError.empty() && payload.is_object()) {
                    for (const json::Value& player : payload["players"].items()) {
                        json::Value row = json::Value::object();
                        row.set("steamId", player["steamId"].as_string());
                        row.set("role", player["role"].as_string_or("player"));
                        row.set("staff", player["staff"].as_bool());
                        players.push_back(std::move(row));
                    }
                }
            }
            result.set("players", std::move(players));
            responder.ok(std::move(result));
        });

    // A player's last analysed maps, their average and the community's, for
    // the "Your play" panel on a profile. Your own when no player is named.
    dispatcher.register_command("profile/analysis", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            json::Value none = json::Value::object();
            none.set("ok", false);
            std::string steamId = trim_copy(params["steamId"].as_string());
            if (steamId.empty()) {
                steamId = std::to_string(host.inventory().status().steamId64);
            }
            const bool digits = !steamId.empty() && steamId.size() <= 20 &&
                                std::all_of(steamId.begin(), steamId.end(),
                                            [](unsigned char c) { return std::isdigit(c) != 0; });
            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            if (!digits || base.empty()) {
                responder.ok(std::move(none));
                return;
            }
            // The Stats page asks for one season: the window it covers, in
            // unix seconds. Without one the host answers for the last 20 maps.
            std::string url = base + "/v1/stats/analysis_player?steamId=" + steamId;
            const long long from = params["from"].as_integer(0);
            const long long to = params["to"].as_integer(0);
            if (from > 0 && to > from) {
                url += "&from=" + std::to_string(from) + "&to=" + std::to_string(to);
            }
            // 14 Nov 2026: 5v5 or Wingman only (the Stats page's switch).
            const std::string mode = stats_mode_param(params);
            if (!mode.empty()) {
                url += "&mode=" + mode;
            }
            const HttpResponse response = http_get_url(url, 6000);
            std::string parseError;
            json::Value payload = response.success && response.statusCode == 200
                                      ? json::parse(response.body, parseError)
                                      : json::Value();
            if (!parseError.empty() || !payload.is_object()) {
                responder.ok(std::move(none));
                return;
            }
            responder.ok(std::move(payload));
        });

    // -- profiles -----------------------------------------------------------

    // One player's public page, in one call.
    //
    // This is request_profile_snapshot() from the classic client: the community
    // backend for inventory and friends, the Elo host for rank and match
    // history. It is one command rather than four because it is one page with
    // one loading state -- and because four independent reads is four chances
    // to show a profile half-belonging to the previous player.
    //
    // Each source records its own failure instead of failing the call. A dead
    // Elo host greys out two cards; it does not blank the page.
    dispatcher.register_command("profile/view", Thread::Background,
        // `identity` comes along for canClearBio below: whether a moderation
        // button is drawn depends on this being an admin BUILD as well as an
        // admin account, which is the same pair the sidebar's Admin entry
        // uses. A whitelisted operator running a player launcher has the
        // account half and not the build half, and every moderation command is
        // compiled out of that build.
        [&host, &prices, trade_item_json, profileCache, identity](const json::Value& params,
                                                                 Responder responder) {
            const unsigned long long own = host.inventory().status().steamId64;
            const std::string requested = trim_copy(params["steamId"].as_string());
            const unsigned long long steamId = requested.empty() ? own : parse_steam_id(requested);
            if (steamId == 0) {
                responder.fail("That player could not be identified.");
                return;
            }
            const bool isOwn = steamId == own;

            // The single most expensive page open in the launcher: up to five
            // serial round trips (friends, partner inventory, partner friends,
            // Elo profile, match history). Keyed by subject-plus-viewer so a
            // sign-in change can never serve one account another's "own"
            // profile view.
            const std::string cacheKey = std::to_string(steamId) + ":" + std::to_string(own);
            if (profileCache->serve(responder, cacheKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(profileCache->fetch_mutex());
            if (profileCache->serve(responder, cacheKey)) {
                return;
            }

            json::Value result = json::Value::object();
            result.set("steamId", std::to_string(steamId));
            result.set("isOwn", isOwn);

            // SPEED: the two Elo reads (rank, match history) do not depend on
            // anything else here, so they are sent now and collected further
            // down, while this thread asks for the friends, bio and inventory.
            // Same two requests and same answers; the page just waits for the
            // slowest of the lot rather than for all of them added up.
            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            const std::string eloSteamId = std::to_string(steamId);
            std::future<HttpResponse> profileAsked;
            std::future<HttpResponse> matchesAsked;
            if (!base.empty()) {
                const std::string profileUrl = base + "/v1/elo/profile?steamId=" + eloSteamId;
                const std::string matchesUrl = base + "/v1/elo/matches?steamId=" + eloSteamId + "&limit=24";
                try {
                    profileAsked = std::async(std::launch::async,
                                              [profileUrl]() { return http_get_url(profileUrl, 4000); });
                    matchesAsked = std::async(std::launch::async,
                                              [matchesUrl]() { return http_get_url(matchesUrl, 5000); });
                } catch (...) {
                    // No thread to be had: whichever was not sent is asked
                    // for below, in turn, exactly as before.
                }
            }

            // --- identity -----------------------------------------------------
            //
            // The persona and the presence both come from relationships this
            // launcher can actually see: its own account, or a friend row.
            // For a stranger neither is knowable, and both are sent as null.
            // The classic page printed "Offline" there, which is a statement
            // about somebody we have no information about.
            std::string persona;
            json::Value presence = json::Value();
            bool friendKnown = false;
            bool friendPending = false;
            if (isOwn) {
                persona = host.inventory().status().personaName;
                // 7 Oct 2026: read on the thread that owns the player's record
                // (this command runs on a background thread).
                host.run_on_state_thread([&]() {
                    if (const PlayerProfile* player = host.state().current_player()) {
                        if (persona.empty()) {
                            persona = player->username;
                        }
                        presence = json::Value(presence_label(host.state().presence_for(player->playerId)));
                    }
                });
            }
            // 22 Oct 2026: the bio, the backpack and the friends list are
            // asked for together, alongside our own friends list below,
            // instead of one after another -- four trips to the host became
            // the time of the slowest.
            struct BioRead {
                std::string bio;
                long long commends = 0;
                long long mvps = -1;  // round MVPs from match history; -1 = older host
            };
            struct InventoryRead {
                bool ok = false;
                std::vector<InventoryItem> items;
                std::vector<long long> showcase;
                std::string error;
            };
            struct FriendsRead {
                bool ok = false;
                std::vector<FriendLinkRow> links;
                std::string error;
            };
            const bool backendReady = host.inventory().ready();
            std::future<BioRead> bioAsked;
            std::future<InventoryRead> inventoryAsked;
            std::future<FriendsRead> partnerFriendsAsked;
            if (backendReady) {
                bioAsked = std::async(std::launch::async, [&host, steamId]() {
                    BioRead read;
                    std::string error;
                    host.inventory().load_player_bio(steamId, read.bio, error, &read.commends, &read.mvps);
                    return read;
                });
                inventoryAsked = std::async(std::launch::async, [&host, steamId]() {
                    InventoryRead read;
                    read.ok = host.inventory().load_partner_inventory(steamId, read.items, read.error, &read.showcase);
                    return read;
                });
                partnerFriendsAsked = std::async(std::launch::async, [&host, steamId]() {
                    FriendsRead read;
                    read.ok = host.inventory().load_partner_friends(steamId, read.links, read.error);
                    return read;
                });
            }
            if (host.inventory().ready() && own != 0) {
                std::vector<FriendLinkRow> links;
                std::string linkError;
                if (host.inventory().list_friends(links, linkError)) {
                    for (const FriendLinkRow& link : links) {
                        if (link.steamId != steamId) {
                            continue;
                        }
                        if (persona.empty()) {
                            persona = link.persona;
                        }
                        if (link.state == 1) {
                            friendKnown = true;
                            presence = json::Value(presence_label(
                                link.presence >= 0 ? presence_from_wire(link.presence)
                                                   : presence_from_last_seen(link.lastSeenAt)));
                        } else if (link.state == 2 || link.state == 3) {
                            friendPending = true;
                        }
                        break;
                    }
                }
            }
            result.set("persona", persona);
            result.set("presence", std::move(presence));
            result.set("isFriend", friendKnown);
            result.set("friendRequestPending", friendPending);

            // --- the bio ------------------------------------------------------
            //
            // Part of profile/view rather than a read of its own, for the
            // reason everything else on this page is: one call, one loading
            // state. It is the cheapest thing here -- a single indexed row --
            // so it does not deserve a second round trip.
            //
            // A failed read is an EMPTY bio, not a failed profile. Nobody
            // should be unable to see someone's rank because the one optional
            // sentence on the page could not be fetched.
            std::string bio;
            long long commends = 0;
            long long hostMvps = -1;  // round MVPs from match history; -1 = older host
            if (bioAsked.valid()) {
                BioRead read = bioAsked.get();
                bio = std::move(read.bio);
                commends = read.commends;
                hostMvps = read.mvps;
            }
            result.set("bio", bio);
            // Commends from teammates, counted on the host. Rides the bio's
            // read for the same one-round-trip reason.
            result.set("commends", commends);
            // The limit travels with the payload so the editor's counter and
            // the launcher's truncation cannot disagree -- the page has no
            // business hard-coding a number the database owns.
            result.set("bioMaxLength", static_cast<long long>(kMaxBioCharacters));
            // Whether THIS viewer may clear it. Answered by the launcher
            // because it is the launcher that will re-check on the way in:
            // this is what decides whether the button is drawn, not whether
            // the action is allowed.
            result.set("canClearBio",
                       !isOwn && identity.adminBuild && host.inventory().status().isAdmin);
            // The display name. Whether this viewer may change it (their own
            // profile, on a community backend), what the Steam persona
            // underneath is -- so the editor can say what "clear" goes back
            // to -- and the length the host will accept.
            // Names are locked once chosen (27 Sep 2026): the editor here is
            // only for the first, free choice. After that, renameInShop says
            // to draw a button to the Shop's Name Change instead.
            result.set("canRename", isOwn && host.inventory().ready() &&
                                        !host.inventory().status().displayNameChosen);
            result.set("renameInShop", isOwn && host.inventory().ready() &&
                                           host.inventory().status().displayNameChosen);
            result.set("steamPersona", isOwn ? host.inventory().status().steamPersonaName
                                             : std::string());
            result.set("nameMaxLength", static_cast<long long>(kDisplayNameMaxLength));
            result.set("nameMinLength", static_cast<long long>(kDisplayNameMinLength));
            // The characters a name may use besides letters and digits, so
            // the editor can refuse the rest as it is typed instead of after
            // a host round trip. The host still decides.
            result.set("nameAllowedExtra", std::string(kDisplayNameAllowedExtra));

            // --- inventory and friends (community backend) --------------------
            json::Value inventory = json::Value::object();
            json::Value friends = json::Value::object();
            if (backendReady) {
                InventoryRead inventoryRead = inventoryAsked.get();
                std::vector<InventoryItem>& items = inventoryRead.items;
                std::string error = inventoryRead.error;
                std::vector<long long>& showcase = inventoryRead.showcase;
                if (inventoryRead.ok) {
                    prices.request(items);
                    const CurrencyDefinition& currency = display_currency();
                    json::Value rows = json::Value::array();
                    for (const InventoryItem& item : items) {
                        // A profile's backpack shows what the grid shows: not
                        // a stock gun somebody stickered.
                        if (is_base_weapon(item)) {
                            continue;
                        }
                        rows.push_back(trade_item_json(item, currency));
                    }
                    inventory.set("known", true);
                    inventory.set("items", std::move(rows));
                    inventory.set("money", currency_json(currency));
                    // M39: the showcase, as host item ids in slot order. The
                    // page matches them against the rows above.
                    json::Value showcaseIds = json::Value::array();
                    for (const long long id : showcase) {
                        showcaseIds.push_back(json::Value(id));
                    }
                    inventory.set("showcase", std::move(showcaseIds));
                } else {
                    inventory.set("known", false);
                    inventory.set("error", error.empty() ? "This inventory is unavailable." : error);
                }

                FriendsRead friendsRead = partnerFriendsAsked.get();
                error = friendsRead.error;
                std::vector<FriendLinkRow>& links = friendsRead.links;
                if (friendsRead.ok) {
                    json::Value rows = json::Value::array();
                    for (const FriendLinkRow& link : links) {
                        // Accepted friendships only. A pending request is not a
                        // public fact about either player.
                        if (link.state != 1) {
                            continue;
                        }
                        json::Value row = json::Value::object();
                        row.set("steamId", std::to_string(link.steamId));
                        row.set("persona", link.persona);
                        row.set("presence", presence_label(
                            link.presence >= 0 ? presence_from_wire(link.presence)
                                               : presence_from_last_seen(link.lastSeenAt)));
                        rows.push_back(std::move(row));
                    }
                    friends.set("known", true);
                    friends.set("rows", std::move(rows));
                } else {
                    friends.set("known", false);
                    friends.set("error", error.empty() ? "This friends list is unavailable." : error);
                }
            } else {
                inventory.set("known", false);
                inventory.set("error", "The community backend is not connected.");
                friends.set("known", false);
                friends.set("error", "The community backend is not connected.");
            }
            result.set("inventory", std::move(inventory));
            result.set("friends", std::move(friends));

            // --- rank and matches (Elo host) ----------------------------------
            json::Value elo = json::Value::object();
            json::Value matches = json::Value::object();
            if (base.empty()) {
                elo.set("known", false);
                matches.set("known", false);
                matches.set("error", "No community host is configured.");
            } else {
                const HttpResponse profileResponse = profileAsked.valid()
                    ? profileAsked.get()
                    : http_get_url(base + "/v1/elo/profile?steamId=" + eloSteamId, 4000);
                std::string parseError;
                const json::Value payload = profileResponse.success && profileResponse.statusCode == 200
                    ? json::parse(profileResponse.body, parseError)
                    : json::Value();
                if (payload["ok"].as_bool()) {
                    elo.set("known", true);
                    elo.set("ratingVisible", payload["ratingVisible"].as_bool());
                    elo.set("placementsPlayed", payload["placementMatchesPlayed"].as_integer());
                    elo.set("placementsRequired", payload["placementMatchesRequired"].as_integer(10));
                    // Withheld during placements, and passed through as null
                    // rather than as a zero that would render as a real rating.
                    elo.set("skillRating", payload["ratingVisible"].as_bool()
                        ? payload["skillRating"] : json::Value());
                    elo.set("rankTier", payload["rankTier"]);
                    // The Wingman rating, under the same rule. Absent from an
                    // older host, and absent here then too.
                    const json::Value& wingmanPayload = payload["wingman"];
                    if (wingmanPayload.is_object()) {
                        const bool wingmanVisible = wingmanPayload["ratingVisible"].as_bool();
                        json::Value wingman = json::Value::object();
                        wingman.set("ratingVisible", wingmanVisible);
                        wingman.set("placementsPlayed", wingmanPayload["placementMatchesPlayed"].as_integer());
                        wingman.set("placementsRequired",
                                    wingmanPayload["placementMatchesRequired"].as_integer(10));
                        wingman.set("skillRating", wingmanVisible ? wingmanPayload["skillRating"] : json::Value());
                        wingman.set("rankTier", wingmanVisible ? wingmanPayload["rankTier"] : json::Value());
                        elo.set("wingman", std::move(wingman));
                    }
                    // The ranks and where each starts, for the next rank bar.
                    set_rank_ladder(elo);
                } else {
                    elo.set("known", false);
                }

                const HttpResponse matchesResponse = matchesAsked.valid()
                    ? matchesAsked.get()
                    : http_get_url(base + "/v1/elo/matches?steamId=" + eloSteamId + "&limit=24", 5000);
                if (matchesResponse.success && matchesResponse.statusCode == 200) {
                    const MatchHistory history = parse_match_history(matchesResponse.body);
                    matches.set("known", true);
                    // Which seasons this player has anything in. Sent with the
                    // page so the season picker exists on first paint; the
                    // per-season figures behind it are a separate, on-demand
                    // read (elo/season-stats) rather than a reason to refetch
                    // the inventory and the friends list.
                    matches.set("seasons", season_numbers_json(history.seasons));

                    json::Value stats = json::Value::object();
                    stats.set("matches", history.stats.matches);
                    stats.set("wins", history.stats.wins);
                    stats.set("losses", history.stats.losses);
                    stats.set("ties", history.stats.ties);
                    stats.set("kills", history.stats.kills);
                    stats.set("deaths", history.stats.deaths);
                    stats.set("damage", history.stats.damage);
                    stats.set("rounds", history.stats.rounds);
                    stats.set("headshots", history.stats.headshots);
                    // 0 means NO ROW has ever reported a headshot, which the
                    // page reads as "no data" rather than as "no headshots".
                    // See LifetimeStats::headshotMatches.
                    stats.set("headshotMatches", history.stats.headshotMatches);
                    matches.set("stats", std::move(stats));

                    json::Value rows = json::Value::array();
                    for (const MatchRow& match : history.matches) {
                        json::Value row = json::Value::object();
                        row.set("matchId", match.matchId);
                        row.set("map", match.mapName);
                        row.set("mode", match.mode);
                        row.set("mapLabel", pretty_map_name(match.mapName));
                        row.set("art", map_art_file(match.mapName));
                        if (match.ratingKnown) {
                            row.set("eloDelta", match.eloDelta);
                            row.set("eloAfter", match.eloAfter);
                            // Rating a moderator gave back for this map (6 Dec 2026).
                            row.set("givenBack", match.givenBack);
                        } else {
                            row.set("eloDelta", json::Value());
                            row.set("eloAfter", json::Value());
                        }
                        row.set("kills", match.kills);
                        row.set("deaths", match.deaths);
                        row.set("headshots", match.headshots);
                        row.set("damage", match.damage);
                        row.set("roundsWon", match.roundsWon);
                        row.set("roundsLost", match.roundsLost);
                        row.set("disconnected", match.disconnected);
                        row.set("placement", match.placement);
                        row.set("timestamp", static_cast<long long>(match.timestamp));
                        rows.push_back(std::move(row));
                    }
                    matches.set("rows", std::move(rows));
                } else {
                    // 404 now means what it says -- no such route, i.e. a
                    // community host running an older launcher. Anything else
                    // is a service that IS there and could not answer, and it
                    // will have said why; quote it rather than guessing.
                    //
                    // The old code guessed "does not serve match history yet"
                    // for every 404, which was the wrong sentence for a host
                    // whose database was simply missing a column -- and the
                    // right one so rarely that it sent the search in the wrong
                    // direction entirely.
                    const std::string hostError = parse_service_error(matchesResponse.body);
                    matches.set("known", false);
                    if (matchesResponse.success && matchesResponse.statusCode == 404) {
                        matches.set("error", hostError.empty()
                            ? std::string("This community host does not serve match history yet.")
                            : hostError);
                    } else if (!hostError.empty()) {
                        matches.set("error", "Match history is unavailable: " + hostError);
                    } else {
                        matches.set("error", std::string("Match history is unavailable right now."));
                    }
                }
            }
            result.set("elo", std::move(elo));
            result.set("matches", std::move(matches));

            // --- what only this launcher knows about ITS OWN account ----------
            //
            // Wallet, MVP stars and premium live in ClientState, which models
            // the signed-in player and nobody else. The classic page read them
            // through a local PlayerProfile lookup that resolves for a stranger
            // only by accident, so they are sent for the viewer's own profile
            // and omitted otherwise, rather than sent as a confident zero.
            if (isOwn) {
                // 7 Oct 2026: on the owning thread, as above. The ban reason
                // is a piece of text, and reading text while another thread
                // rewrites it can crash.
                host.run_on_state_thread([&]() {
                const PlayerProfile* player = host.state().current_player();
                if (player != nullptr) {
                    json::Value account = json::Value::object();
                    set_money(account, "wallet", player->walletBalanceCents, display_currency());
                    // The host's count from match history when it has one;
                    // the local counter (never updated by the new match flow,
                    // so it sat at 0) only for an older host.
                    account.set("mvpStars", hostMvps >= 0 ? hostMvps : static_cast<long long>(player->totalMvpStars));
                    account.set("premium", player->premiumTier != 0);
                    account.set("supporterBadge", player->supporterBadge);
                    account.set("banned", player->banned);
                    account.set("banReason", player->banReason);
                    account.set("banExpiresAt", static_cast<long long>(player->banExpiresAt));
                    account.set("wins", player->wins);
                    account.set("losses", player->losses);
                    result.set("account", std::move(account));
                }
                });
            }
            profileCache->store(cacheKey, result);
            responder.ok(std::move(result));
        });

    /**
     * Writes YOUR OWN profile bio. An empty string clears it.
     *
     * NO SUBJECT PARAMETER, deliberately. The account this launcher is signed
     * in as is the only profile this command can write, so there is no shape
     * of the request -- malformed, replayed or hand-crafted in the console --
     * that puts text on somebody else's page. Moderation is a separate,
     * admin-gated command below, and it can only ever clear.
     *
     * The launcher SANITISES rather than refuses: control characters and
     * newlines go, runs of whitespace collapse, and anything past the limit is
     * cut on a character boundary. A save that silently tidies is better than
     * a rejection an editor has to explain -- and the page is told the limit
     * (profile/view's bioMaxLength) so it can count down to it rather than
     * discover it.
     */
    /**
     * Commends a teammate from a recent match (the scoreboard's button). The
     * host checks everything: same match, same side, within 7 days, once.
     */
    dispatcher.register_command("player/commend", Thread::Background,
        [&host, profileCache](const json::Value& params, Responder responder) {
            const unsigned long long target =
                std::strtoull(params["steamId"].as_string().c_str(), nullptr, 10);
            std::string error;
            if (!host.inventory().commend_player(target, params["matchId"].as_string(), error)) {
                responder.fail(error.empty() ? "That commend could not be saved." : error);
                return;
            }
            // Their profile's total moved.
            profileCache->invalidate();
            json::Value result = json::Value::object();
            result.set("message", "Commended.");
            responder.ok(std::move(result));
        });

    // The role the player picks for the personal coach on each side ("" =
    // let the coach work it out). Coach and Stats page only (22 Dec 2026).
    // 22 Dec 2026, the personal coach (Supporter and above): the signed-in
    // player's own coach for a map (matchId; none = their newest map), or
    // with role: true their own role and the coach's suggestion. The host
    // decides access from its own records (POST /v1/stats/coach) and answers
    // access "open", "locked" or "unknown". Anything that goes wrong here is
    // "unknown" too: a member is told to try again, never that they have not paid.
    dispatcher.register_command("profile/coach", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            json::Value result = json::Value::object();
            result.set("access", "unknown");
            const video_upload::HostAccess access = video_host_access(host);
            if (access.base.empty() || access.steamId == 0 || access.identityToken.empty()) {
                responder.ok(std::move(result));
                return;
            }
            json::Value body = json::Value::object();
            body.set("steamId", std::to_string(access.steamId));
            body.set("token", access.identityToken);
            if (params["role"].as_bool()) {
                body.set("role", true);
                body.set("mode", params["mode"].as_string());
            } else if (!params["matchId"].as_string().empty()) {
                body.set("matchId", params["matchId"].as_string());
            }
            // The first-matches screen's one free line (22 Dec 2026).
            if (params["first"].as_bool()) {
                body.set("first", true);
                body.set("matchId", params["matchId"].as_string());
                const HttpResponse sent = http_post_url(access.base + "/v1/stats/coach", body.serialize(), 8000);
                std::string sentError;
                const json::Value said = sent.success && sent.statusCode == 200 ? json::parse(sent.body, sentError) : json::Value();
                if (sentError.empty() && said["ok"].as_bool() && said["access"].as_string() == "first") {
                    result.set("access", "first");
                    if (said["line"].is_object()) result.set("line", said["line"]);
                }
                responder.ok(std::move(result));
                return;
            }
            const HttpResponse response = http_post_url(access.base + "/v1/stats/coach", body.serialize(), 8000);
            std::string parseError;
            const json::Value answer = response.success && response.statusCode == 200
                                           ? json::parse(response.body, parseError)
                                           : json::Value();
            const std::string said = answer.is_object() ? answer["access"].as_string() : std::string();
            if (parseError.empty() && answer["ok"].as_bool() && (said == "open" || said == "locked")) {
                result.set("access", said);
                if (said == "open") {
                    result.set("coach", answer["coach"]);
                    if (answer.has("coachRole")) result.set("coachRole", answer["coachRole"]);
                }
            }
            responder.ok(std::move(result));
        });

    // 22 Dec 2026, the Sunday coaching session: the signed-in player's
    // sessions (opened: true marks them read), or with peek: true only
    // whether one is unread, for the dot on Stats. The host decides access the
    // same way as the coach; a locked player still gets their old sessions.
    // Anything that goes wrong is access "unknown": try again, never "not paid".
    dispatcher.register_command("profile/coaching", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            json::Value result = json::Value::object();
            result.set("access", "unknown");
            result.set("enabled", false);
            result.set("unread", false);
            const video_upload::HostAccess access = video_host_access(host);
            if (access.base.empty() || access.steamId == 0 || access.identityToken.empty()) {
                responder.ok(std::move(result));
                return;
            }
            const bool peek = params["peek"].as_bool();
            json::Value body = json::Value::object();
            body.set("steamId", std::to_string(access.steamId));
            body.set("token", access.identityToken);
            // "Was this useful?" for one week: answered with ok only.
            if (params.has("useful") && params["week"].is_number()) {
                body.set("useful", params["useful"].as_bool());
                body.set("week", params["week"].as_integer(0));
                const HttpResponse sent = http_post_url(access.base + "/v1/stats/coach", body.serialize(), 8000);
                std::string sentError;
                const json::Value said = sent.success && sent.statusCode == 200 ? json::parse(sent.body, sentError) : json::Value();
                if (!sentError.empty() || !said["ok"].as_bool()) {
                    responder.fail("That could not be saved. Try again in a moment.");
                    return;
                }
                result.set("saved", true);
                responder.ok(std::move(result));
                return;
            }
            body.set(peek ? "peek" : "sessions", true);
            if (params["opened"].as_bool()) body.set("opened", true);
            const HttpResponse response = http_post_url(access.base + "/v1/stats/coach", body.serialize(), 8000);
            std::string parseError;
            const json::Value answer = response.success && response.statusCode == 200
                                           ? json::parse(response.body, parseError)
                                           : json::Value();
            if (!parseError.empty() || !answer.is_object() || !answer["ok"].as_bool()) {
                responder.ok(std::move(result));
                return;
            }
            // An older host answers a coach instead: the session is not there yet.
            if (!answer.has("enabled")) {
                responder.ok(std::move(result));
                return;
            }
            result.set("enabled", answer["enabled"].as_bool());
            result.set("unread", answer["unread"].as_bool());
            const std::string said = answer["access"].as_string();
            if (!peek && (said == "open" || said == "locked")) {
                result.set("access", said);
                result.set("sessions", answer["sessions"]);
                result.set("lastWeek", answer["lastWeek"]);
                result.set("readyAt", answer["readyAt"]);
            }
            responder.ok(std::move(result));
        });

    // 23 Dec 2026, Your 2026: the signed-in player's own year card, decided
    // on the host (POST /v1/stats/coach with yearCard). event counts what they
    // did with it (opened, saved, copied, text, report), once a day each.
    // Anything that goes wrong is "failed": the page says try again later.
    dispatcher.register_command("profile/year-card", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            json::Value result = json::Value::object();
            result.set("show", false);
            const video_upload::HostAccess access = video_host_access(host);
            if (access.base.empty() || access.steamId == 0 || access.identityToken.empty()) {
                result.set("failed", true);
                responder.ok(std::move(result));
                return;
            }
            json::Value body = json::Value::object();
            body.set("steamId", std::to_string(access.steamId));
            body.set("token", access.identityToken);
            body.set("yearCard", true);
            // Every year (29 Dec 2026): this launcher shows the year the host names.
            body.set("years", true);
            const std::string event = params["event"].as_string();
            if (!event.empty()) body.set("event", event);
            const HttpResponse response = http_post_url(access.base + "/v1/stats/coach", body.serialize(), 8000);
            std::string parseError;
            const json::Value answer = response.success && response.statusCode == 200
                                           ? json::parse(response.body, parseError)
                                           : json::Value();
            if (!parseError.empty() || !answer.is_object() || !answer["ok"].as_bool()) {
                result.set("failed", true);
                responder.ok(std::move(result));
                return;
            }
            // An older host answers a coach instead: no card there yet.
            if (!answer.has("show")) {
                responder.ok(std::move(result));
                return;
            }
            result.set("show", answer["show"].as_bool());
            if (answer["show"].as_bool()) {
                result.set("card", answer["card"]);
                if (answer.has("year")) result.set("year", answer["year"]);  // an older host has none: 2026
                if (answer["trial"].as_bool()) result.set("trial", true);  // staff only, 26 to 29 December
                result.set("first", answer["first"]);
                result.set("last", answer["last"]);
                // Year recap (24 Dec 2026): "What we did with 2026".
                if (answer["ours"].is_object()) result.set("ours", answer["ours"]);
            }
            if (answer.has("staff")) result.set("staff", answer["staff"]);
            responder.ok(std::move(result));
        });

    // 23 Dec 2026, Your 2026: the picture the page drew (PNG in base64) into
    // Pictures\CSGO Project. Answers the full path it was saved as.
    dispatcher.register_command("profile/year-card-save", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const std::string text = params["png"].as_string();
            std::string png;
            std::string path;
            if (text.empty() || text.size() > 24 * 1024 * 1024 || !team_logo::base64_decode(text, png) ||
                !year_card_files::save_picture(png, static_cast<int>(params["year"].as_integer(2026)), path)) {
                responder.fail("The picture could not be saved.");
                return;
            }
            json::Value result = json::Value::object();
            result.set("path", path);
            responder.ok(std::move(result));
        });

    dispatcher.register_command("profile/coach-role-set", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            std::string error;
            if (!host.inventory().set_own_coach_role(params["t"].as_string(), params["ct"].as_string(),
                                                     params["igl"].as_bool(), error)) {
                responder.fail(error.empty() ? "That role could not be saved." : error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("message", "Role saved.");
            responder.ok(std::move(result));
        });

    dispatcher.register_command("profile/bio-set", Thread::Background,
        [&host, profileCache](const json::Value& params, Responder responder) {
            std::string error;
            if (!host.inventory().set_own_bio(params["bio"].as_string(), error)) {
                responder.fail(error.empty() ? "That bio could not be saved." : error);
                return;
            }
            // Every cached profile carries a bio, including this player's as
            // other people's pages have cached it. Invalidated whole rather
            // than patched: the cache is keyed by subject AND viewer, so there
            // is no single entry to correct.
            profileCache->invalidate();

            json::Value result = json::Value::object();
            result.set("message", params["bio"].as_string().empty() ? "Bio cleared."
                                                                    : "Bio saved.");
            responder.ok(std::move(result));
        });

    /**
     * Sets the signed-in player's display name; "" goes back to the Steam
     * persona. The host validates (length, uniqueness among chosen names, one
     * change a day) and stores the sanitised form, which the launcher adopts
     * and mirrors into the local profile -- so the header, the profile, the
     * matchmaking host and every friend's list agree on the new name at
     * once. Thread::Caller because the local profile lives on that thread;
     * the host round trip inside is short and rare.
     */
    // 7 Oct 2026: on a background thread. It used to run on the window's own
    // thread, and it waits for the community host, so the whole launcher
    // froze until the host answered. The player's record is still changed on
    // the thread that owns it.
    dispatcher.register_command("profile/name-set", Thread::Background,
        [&host, &dispatcher, profileCache, friendsCache, notify_discord_name](
            const json::Value& params, Responder responder) {
            const std::string requested = params["name"].as_string();
            std::string error;
            if (!host.inventory().set_own_display_name(requested, error)) {
                responder.fail(error.empty() ? "That name could not be saved." : error);
                return;
            }
            const std::string shown = host.inventory().status().personaName;
            host.run_on_state_thread([&]() { host.state().set_current_username(shown); });
            // Every cached page that prints this player's name: their own
            // profile as anyone has cached it, and the friends lists that
            // carry it. The header follows social.changed.
            profileCache->invalidate();
            friendsCache->invalidate();
            dispatcher.emit("social.changed");
            // Their Discord nickname follows (only if they have linked).
            notify_discord_name(host.inventory().status().steamId64);

            json::Value result = json::Value::object();
            result.set("name", shown);
            result.set("message", requested.empty() ? "Back to your Steam name, " + shown + "."
                                                    : "You are now " + shown + ".");
            responder.ok(std::move(result));
        });

    /**
     * M39: sets the signed-in player's profile showcase -- up to eight host
     * item ids, in the order they should appear. Empty clears it. The subject
     * is always the signed-in account, exactly like the bio.
     */
    dispatcher.register_command("profile/showcase-set", Thread::Background,
        [&host, profileCache](const json::Value& params, Responder responder) {
            std::vector<long long> itemIds;
            for (const json::Value& id : params["itemIds"].items()) {
                const long long value = id.as_integer(0);
                if (value > 0) {
                    itemIds.push_back(value);
                }
            }
            if (itemIds.size() > 8) {
                responder.fail("A showcase holds at most 8 items.");
                return;
            }
            std::string error;
            if (!host.inventory().set_profile_showcase(itemIds, error)) {
                responder.fail(error.empty() ? "That showcase could not be saved." : error);
                return;
            }
            profileCache->invalidate();
            json::Value result = json::Value::object();
            result.set("message", itemIds.empty() ? "Showcase cleared." : "Showcase saved.");
            responder.ok(std::move(result));
        });

    /**
     * Clears somebody else's bio. Admin only, re-authorised by the launcher.
     *
     * CLEAR, NEVER SET. An admin can take abuse off a profile; nothing here
     * lets one put words in another player's mouth, because a moderation tool
     * that can write is a moderation tool that can impersonate. Gated on the
     * ban capability -- removing what somebody wrote about themselves is the
     * same authority as removing their account, and a smaller version of it --
     * and written to the audit log by the layer that performs it.
     */
    dispatcher.register_command("admin/bio-clear", Thread::Background,
        [&host, profileCache](const json::Value& params, Responder responder) {
            const unsigned long long subject =
                parse_steam_id(trim_copy(params["steamId"].as_string()));
            if (subject == 0) {
                responder.fail("That player could not be identified.");
                return;
            }
            std::string error;
            if (!host.inventory().clear_player_bio(subject, error)) {
                responder.fail(error.empty() ? "That bio could not be cleared." : error);
                return;
            }
            profileCache->invalidate();

            json::Value result = json::Value::object();
            result.set("message", "Bio cleared.");
            responder.ok(std::move(result));
        });

    // Files a report against a player.
    //
    // The payload STRING is assembled here, in the same order and with the same
    // separators the classic modal used, because the admin panel shows it
    // verbatim and a moderator reading two formats is a moderator reading one
    // of them wrong. The page sends the parts; it does not compose the text.
    dispatcher.register_command("profile/report", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const unsigned long long subject =
                parse_steam_id(trim_copy(params["steamId"].as_string()));
            if (subject == 0) {
                responder.fail("That player could not be identified.");
                return;
            }
            if (subject == host.inventory().status().steamId64) {
                responder.fail("You cannot report yourself.");
                return;
            }

            // The four the classic modal offered, in its order, then Trolling
            // (added 7 Oct 2026). The page sends indices rather than labels so
            // a renamed preset cannot be smuggled into a report body. New
            // reasons go on the END: the numbers are shared with the page, and
            // moving one would file reports under the wrong reason.
            static const std::array<const char*, 5> kReasonLabels = {
                "Smurfing",
                "Cheating",
                "Abusive text chat",
                "Abusive voice chat",
                "Trolling"
            };

            std::string reasons;
            for (const json::Value& entry : params["reasons"].items()) {
                const long long index = entry.as_integer(-1);
                if (index < 0 || index >= static_cast<long long>(kReasonLabels.size())) {
                    continue;
                }
                if (!reasons.empty()) {
                    reasons += ", ";
                }
                reasons += kReasonLabels[static_cast<std::size_t>(index)];
            }
            if (reasons.empty()) {
                responder.fail("Select at least one report reason.");
                return;
            }
            std::string explanation = trim_copy(params["explanation"].as_string());
            if (explanation.empty()) {
                responder.fail("A report explanation is required.");
                return;
            }
            if (explanation.size() > 2000) {
                explanation.resize(2000);  // 7 Oct 2026: a sensible limit
            }

            std::string payload = "Reasons: " + reasons;
            const std::string rounds = trim_copy(params["rounds"].as_string()).substr(0, 200);
            if (!rounds.empty()) {
                payload += " | Rounds: " + rounds;
            }
            payload += " | Explanation: " + explanation;
            // The report body is one field in one row, but it is written by a
            // player about another player, so it goes through the same newline
            // guard every other player-authored value crosses on.
            payload = sanitize_field_value(std::move(payload));

            std::string error;
            // From a match scoreboard: the match rides along, so moderators
            // can open that match and its recording from the report.
            std::string matchId = trim_copy(params["matchId"].as_string());
            if (matchId.size() > 190) {
                matchId.clear();
            }
            if (!host.inventory().submit_player_report(subject, payload, error, sanitize_field_value(matchId))) {
                responder.fail(error.empty() ? "The report could not be filed." : "Report failed: " + error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("message", "Report submitted to the community moderators.");
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
