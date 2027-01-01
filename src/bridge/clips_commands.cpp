// ---------------------------------------------------------------------------
// Highlight clips: "clips/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// In clips_commands.cpp.
ClipRule ask_clip_rule(AppHost& host, unsigned long long steamId64)
{
    ClipRule rule;
    const std::string& serviceUrl = host.inventory().configured_service_url();
    const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
    if (base.empty() || steamId64 == 0) {
        return rule;
    }
    const HttpResponse response = http_get_url(base + "/v1/stats/perks?steamId=" + std::to_string(steamId64), 6000);
    std::string parseError;
    const json::Value payload =
        response.success && response.statusCode == 200 ? json::parse(response.body, parseError) : json::Value();
    if (!parseError.empty() || !payload.is_object()) {
        return rule;
    }
    if (payload["supporter"].as_bool()) {
        rule.member = true;
        rule.role = payload["role"].as_string();
    }
    if (member_perks_clips_mode_ok(payload["clips"].as_string())) {
        rule.mode = payload["clips"].as_string();
    }
    const json::Value& limits = payload["limits"];
    if (limits.is_object()) {
        rule.freeClips = static_cast<int>(std::max<long long>(0, limits["freeClips"].as_integer(1)));
        rule.lockReplay = limits["replay"].as_bool(false);
        rule.replayHours = static_cast<int>(std::max<long long>(0, limits["replayHours"].as_integer(24)));
        rule.lockStats = limits["stats"].as_bool(false);
        rule.lockCoach = limits["coach"].as_bool(false);
    }
    return rule;
}

// How many clips this account may make today under the rule: -1 as many as
// they like, otherwise the free allowance (19 Nov 2026).
int clip_limit_for(const ClipRule& rule, bool staff)
{
    MemberPerks rules;
    rules.clips = rule.mode;
    rules.freeClipsPerDay = rule.freeClips;
    return member_perks_clip_limit(rules, staff, rule.member);
}

// The starting values ("instancebaseline") the game server's own recording of
// this player's match has, for a recording the player's game saved without
// some of them (11 Oct 2026, see clips::fill_missing_baselines). Asked for
// only when one is needed. Class number -> its details; empty when the host
// has none for the match (yet), or cannot be reached.
std::function<std::vector<std::map<std::string, std::string>>()> server_baselines_asker(
    AppHost& host, unsigned long long steamId64, const std::string& map, long long endedAt)
{
    return [&host, steamId64, map, endedAt]() {
        std::vector<std::map<std::string, std::string>> out;
        const std::string& serviceUrl = host.inventory().configured_service_url();
        const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
        std::string plainMap;
        for (const char c : map) {
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') {
                plainMap.push_back(c);
            }
        }
        if (base.empty() || steamId64 == 0 || plainMap.empty() || endedAt <= 0) {
            return out;
        }
        const HttpResponse response =
            http_get_url(base + "/v1/stats/analysis_baselines?steamId=" + std::to_string(steamId64) + "&map=" +
                             plainMap + "&endedAt=" + std::to_string(endedAt),
                         12000);
        std::string parseError;
        const json::Value payload =
            response.success && response.statusCode == 200 ? json::parse(response.body, parseError) : json::Value();
        if (!parseError.empty() || !payload.is_object() || !payload["ok"].as_bool() ||
            !payload["matches"].is_array()) {
            log_info("core", "clip: the host has no starting values from the game server for this match");
            return out;
        }
        for (const json::Value& match : payload["matches"].items()) {
            std::map<std::string, std::string> values;
            for (const json::Value& entry : match["baselines"].items()) {
                std::string bytes;
                const std::string name = entry["name"].as_string();
                if (!name.empty() && name.size() <= 8 &&
                    team_logo::base64_decode(entry["data"].as_string(), bytes) && !bytes.empty()) {
                    values[name] = std::move(bytes);
                }
            }
            if (!values.empty()) {
                log_info("core", "clip: the host sent " + std::to_string(values.size()) +
                                     " starting values from the game server's recording of match " +
                                     match["matchId"].as_string());
                out.push_back(std::move(values));
            }
        }
        return out;
    };
}

// The Demos page names one recording instead of a match (10 Nov 2026). Fills
// a clip request from it: the recording itself, its map and when it ended
// (for asking the host for the game server's starting values), and the
// player's username so the reader can find them by name when the recording
// has nobody with their Steam account. False, with `why`, when the page named
// something that is not one of the recordings it lists.
bool clip_request_from_demo(AppHost& host, const json::Value& params, clips::Request& request, std::string& why)
{
    const std::filesystem::path path = demos::demo_path(GameLaunchSettings::load(), params["demo"].as_string());
    if (path.empty()) {
        why = "That recording is not on this PC any more.";
        return false;
    }
    const demos::Header header = demos::read_header(path);
    if (!header.ok) {
        why = "That file is not a match recording the game can play.";
        return false;
    }
    // The name from identity_snapshot(), not status(): this runs on a
    // bridge worker, and status_.personaName can be rewritten on another
    // thread at the same moment (a sign-in, a name change), which can crash a
    // copy of it (10 Nov 2026 sweep).
    const InventoryManager::IdentitySnapshot identity = host.inventory().identity_snapshot();
    request.recording = path;
    request.map = header.map;
    request.endedAt = demos::ended_at(path);
    request.steamId = host.inventory().status().steamId64;
    if (host.inventory().status().displayNameChosen) {
        request.playerName = identity.personaName;
    }
    request.serverBaselines = server_baselines_asker(host, request.steamId, request.map, request.endedAt);
    return true;
}

// Registers every command the pages can call about highlight clips.
void register_clips_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;
    GameProcess& game = context.game;

    // Highlight clips (4 Oct 2026): a video of your best moment of a match,
    // made on this PC from the recording the game saved (clip_maker.hpp).
    // An extra for staff and for players with a Supporter or Supporter+
    // membership (called Donator and Supporter until 5 Oct 2026; the website
    // still answers with the old words "donator" and "supporter" underneath);
    // the host is only asked which role the account holds.
    dispatcher.register_command("clips/make", Thread::Background,
        [&host, &game](const json::Value& params, Responder responder) {
            const auto as_json = [](const clips::Status& status) {
                json::Value result = json::Value::object();
                result.set("state", status.state);
                result.set("message", status.message);
                result.set("file", status.file);
                result.set("percent", static_cast<long long>(status.percent));
                return result;
            };
            const auto account = host.inventory().status();
            // 7 Oct 2026: the owners' switch decides. "members" is staff and
            // members as before, "everyone" is every player, "off" is nobody.
            MemberPerks rules;
            const ClipRule rule = ask_clip_rule(host, account.steamId64);
            rules.clips = rule.mode;
            if (!member_perks_may_clip(rules, account.isAdmin, rule.member)) {
                responder.fail(rule.mode == "off"
                                   ? "Video clips are switched off at the moment."
                                   : "Video clips come with the Supporter and Supporter+ memberships.");
                return;
            }
            // 19 Nov 2026, free and paid limits: players without a membership
            // make a set number of clips a UK day (1 unless the owners change
            // it). Counted on the host, and only once the clip is made, so a
            // clip that fails does not use up the day's one.
            const int clipLimit = clip_limit_for(rule, account.isAdmin);
            bool countThisClip = false;
            if (clipLimit == 0) {
                responder.fail("Video clips come with the Supporter and Supporter+ memberships.");
                return;
            }
            if (clipLimit > 0) {
                int used = 0;
                std::string countError;
                if (host.inventory().clip_uses_today(used, countError)) {
                    if (used >= clipLimit) {
                        responder.fail(std::string(clipLimit == 1 ? "You've made your free clip for today."
                                                                  : "You've made your free clips for today.") +
                                       " Supporter and Supporter+ make as many as they like. Free clips come "
                                       "back at midnight UK time.");
                        return;
                    }
                    countThisClip = true;
                } else if (countError.rfind("old host:", 0) != 0) {
                    // The host could not be asked just now: let this one go
                    // ahead rather than stop a player for our fault, and still
                    // count it when it is made.
                    log_warn("core", "clip: today's clip count could not be read (" + countError + ")");
                    countThisClip = true;
                }
            }
            clips::Request request;
            if (!params["demo"].as_string().empty()) {
                // 10 Nov 2026: from a recording on the Demos page.
                std::string why;
                if (!clip_request_from_demo(host, params, request, why)) {
                    responder.fail(why);
                    return;
                }
            } else {
                const std::string map = trim_copy(params["map"].as_string());
                const long long endedAt = params["endedAt"].as_integer(0);
                if (map.empty() || endedAt <= 0) {
                    responder.fail("Which match?");
                    return;
                }
                request.map = map;
                request.endedAt = endedAt;
                request.steamId = account.steamId64;
                request.serverBaselines = server_baselines_asker(host, account.steamId64, map, endedAt);
            }
            if (account.steamId64 == 0) {
                responder.fail("Still signing in. Try again in a moment.");
                return;
            }
            // The title card, drawn by the page (ui/src/clipCard.ts) and sent
            // as a PNG picture in base64. A card that does not decode, or is
            // far bigger than a card should be, is left out; the clip is
            // still made.
            const std::string card = params["card"].as_string();
            if (!card.empty() && card.size() < 6 * 1024 * 1024) {
                std::string png;
                if (team_logo::base64_decode(card, png) && png.size() > 8 && png.compare(1, 3, "PNG") == 0) {
                    request.introCardPng = std::move(png);
                }
            }
            if (countThisClip) {
                request.onDone = [&host]() {
                    int uses = 0;
                    std::string why;
                    if (!host.inventory().record_clip_use(uses, why)) {
                        log_warn("core", "clip: the clip was made but could not be counted (" + why + ")");
                    }
                };
            }
            const GameLaunchSettings settings = GameLaunchSettings::load();
            clips::start(game, host.state(), settings, module_directory(), request);
            responder.ok(as_json(clips::status()));
        });

    // What the player's best highlight of a match is, read from their own
    // recording: the page draws the clip's title card from this, then calls
    // clips/make. Background because a long match takes seconds to read.
    dispatcher.register_command("clips/find", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const auto account = host.inventory().status();
            clips::Request request;
            if (!params["demo"].as_string().empty()) {
                // 10 Nov 2026: from a recording on the Demos page.
                std::string why;
                if (!clip_request_from_demo(host, params, request, why)) {
                    responder.fail(why);
                    return;
                }
            } else {
                request.map = trim_copy(params["map"].as_string());
                request.endedAt = params["endedAt"].as_integer(0);
                request.steamId = account.steamId64;
                if (request.map.empty() || request.endedAt <= 0) {
                    responder.fail("Which match?");
                    return;
                }
                request.serverBaselines =
                    server_baselines_asker(host, request.steamId, request.map, request.endedAt);
            }
            if (request.steamId == 0) {
                responder.fail("Still signing in. Try again in a moment.");
                return;
            }
            const clips::Found found = clips::find(GameLaunchSettings::load(), module_directory(), request);
            if (!found.ok) {
                responder.fail(found.error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("round", found.round);
            result.set("kills", found.kills);
            result.set("versus", found.versus);
            result.set("kind", found.kind);
            result.set("title", found.title);
            json::Value tags = json::Value::array();
            for (const std::string& tag : found.tags) {
                tags.push_back(json::Value(tag));
            }
            result.set("tags", std::move(tags));
            responder.ok(std::move(result));
        });

    // Whether this match's highlight has already been made into a video on
    // this PC, and opening that video in the player's usual video player
    // (5 Oct 2026). The page only names the match; the file is found here, so
    // the page can never ask for some other file to be opened.
    dispatcher.register_command("clips/existing", Thread::Background,
        [](const json::Value& params, Responder responder) {
            clips::Request request;
            request.map = trim_copy(params["map"].as_string());
            request.endedAt = params["endedAt"].as_integer(0);
            // 10 Nov 2026: or one recording from the Demos page.
            request.recording = demos::demo_path(GameLaunchSettings::load(), params["demo"].as_string());
            const std::filesystem::path video = clips::existing(GameLaunchSettings::load(), request);
            json::Value result = json::Value::object();
            result.set("file", video.u8string());
            responder.ok(std::move(result));
        });

    dispatcher.register_command("clips/open", Thread::Background,
        [](const json::Value& params, Responder responder) {
            clips::Request request;
            request.map = trim_copy(params["map"].as_string());
            request.endedAt = params["endedAt"].as_integer(0);
            request.recording = demos::demo_path(GameLaunchSettings::load(), params["demo"].as_string());
            const std::filesystem::path video = clips::existing(GameLaunchSettings::load(), request);
            if (video.empty()) {
                responder.fail("The clip is not on this PC any more. Make it again.");
                return;
            }
            if (!clips::open_video(video)) {
                responder.fail("Windows could not open the clip. It is saved at " + video.u8string());
                return;
            }
            json::Value result = json::Value::object();
            result.set("file", video.u8string());
            responder.ok(std::move(result));
        });

    // The Clips page (7 Oct 2026): every finished clip on this PC, newest
    // first. It only reads the cs_clips folder. Clips with an old kind of
    // name are renamed behind it ("tidying" is true while that goes on, and
    // the page asks again), so the list never waits for a recording to be read.
    dispatcher.register_command("clips/list", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            const GameLaunchSettings settings = GameLaunchSettings::load();
            const unsigned long long steamId = host.inventory().status().steamId64;
            const std::vector<clips::ClipFile> found = clips::list(settings, module_directory(), steamId);
            const bool tidying = clips::rename_old_clips_soon(settings, module_directory(), steamId);
            json::Value list = json::Value::array();
            for (const clips::ClipFile& clip : found) {
                json::Value row = json::Value::object();
                row.set("file", clip.file);
                row.set("title", clip.title);
                row.set("map", clip.map);
                row.set("round", clip.round);
                row.set("playedAt", clip.playedAt);
                row.set("madeAt", clip.madeAt);
                row.set("bytes", clip.bytes);
                list.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("clips", std::move(list));
            result.set("tidying", tidying);
            result.set("folder", clips::clips_folder(settings).u8string());
            responder.ok(std::move(result));
        });

    // Where the page can play those clips from: the clips folder as web
    // addresses. Thread::Caller because the web view belongs to the window.
    dispatcher.register_command("clips/player", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            const std::filesystem::path folder = clips::clips_folder(GameLaunchSettings::load());
            std::error_code ec;
            json::Value result = json::Value::object();
            result.set("base", folder.empty() || !std::filesystem::is_directory(folder, ec)
                                   ? std::string()
                                   : window.map_clips_folder(folder.u8string()));
            responder.ok(std::move(result));
        });

    // One clip from the Clips page, by its file name: opened in the player's
    // usual video player, shown in its folder, or deleted. Only the plain
    // name of a .mp4 inside the clips folder is accepted (clips::clip_path).
    dispatcher.register_command("clips/open-file", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const std::filesystem::path video =
                clips::clip_path(GameLaunchSettings::load(), params["file"].as_string());
            const bool show = params["show"].as_bool();
            if (video.empty()) {
                responder.fail("That clip is not on this PC any more.");
                return;
            }
            if (!(show ? clips::show_in_folder(video) : clips::open_video(video))) {
                responder.fail("Windows could not open the clip. It is saved at " + video.u8string());
                return;
            }
            json::Value result = json::Value::object();
            result.set("file", video.u8string());
            responder.ok(std::move(result));
        });

    dispatcher.register_command("clips/delete", Thread::Background,
        [](const json::Value& params, Responder responder) {
            if (!clips::remove_clip(GameLaunchSettings::load(), params["file"].as_string())) {
                responder.fail("The clip could not be deleted. Close it if it is open in a video player.");
                return;
            }
            responder.ok(json::Value::object());
        });

    dispatcher.register_command("clips/status", Thread::Caller,
        [](const json::Value&, Responder responder) {
            const clips::Status status = clips::status();
            json::Value result = json::Value::object();
            result.set("state", status.state);
            result.set("message", status.message);
            result.set("file", status.file);
            result.set("percent", static_cast<long long>(status.percent));
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
