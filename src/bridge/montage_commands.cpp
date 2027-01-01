// ---------------------------------------------------------------------------
// The Montage Maker: "montage/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers the commands for the Montage Maker.
void register_montage_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;
    GameProcess& game = context.game;
    MatchmakingSession& matchmaking = context.matchmaking;
    SessionOps& session = context.session;

    // -- montage (28 Nov 2026) -------------------------------------------------
    //
    // The Montage page in the Misc menu: raw footage for frag movies (see
    // "THE MONTAGE MAKER" in clip_maker.hpp). The player picks one of their
    // own recordings (demos/list), the page lists every kill they made in it
    // (montage/read), they tick the ones to film and press Film
    // (montage/film), and the page follows it with montage/status. The
    // footage lands in csgo\cs_montage (montage/list).
    //
    // WHO: Supporter and above, and staff. Not the owners' clips switch, and
    // not the free daily clip: that is for highlight clips. Asked of the host
    // every time, the same question highlight clips ask.

    // A game server's own recording (not from one player's eyes): the views
    // other than the player's own eyes need one.
    const auto montage_server_recording = [](const std::filesystem::path& recording) {
        std::string client = demos::read_header(recording).client;
        std::transform(client.begin(), client.end(), client.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        // 12 Dec 2026: a real game server recording calls itself "GOTV Demo",
        // so an exact match on "gotv" turned every one of them away and the
        // camera views could never be used. Same test as the recordings list
        // (demo_list.cpp), which is why that list still showed the tag.
        return client.find("gotv") != std::string::npos || client.find("sourcetv") != std::string::npos;
    };

    dispatcher.register_command("montage/access", Thread::Background,
        [&host, &game](const json::Value&, Responder responder) {
            // 29 Nov 2026: a camera points session whose game was still open
            // when the launcher closed gets the player's settings file back.
            {
                const GameLaunchSettings settings = GameLaunchSettings::load();
                clips::montage_camera_put_right(settings, game.any_running(settings));
            }
            const auto account = host.inventory().status();
            json::Value result = json::Value::object();
            if (account.steamId64 == 0) {
                result.set("allowed", false);
                result.set("signedIn", false);
                responder.ok(std::move(result));
                return;
            }
            const ClipRule rule = ask_clip_rule(host, account.steamId64);
            result.set("allowed", account.isAdmin || rule.member);
            result.set("signedIn", true);
            responder.ok(std::move(result));
        });

    // Every kill the player made in one recording. Background: a long match
    // takes several seconds to read.
    dispatcher.register_command("montage/read", Thread::Background,
        [&host, montage_server_recording](const json::Value& params, Responder responder) {
            clips::Request named;
            std::string why;
            if (!clip_request_from_demo(host, params, named, why)) {
                responder.fail(why);
                return;
            }
            if (named.steamId == 0) {
                responder.fail("Still signing in. Try again in a moment.");
                return;
            }
            clips::MontageRequest request;
            request.recording = named.recording;
            request.steamId = named.steamId;
            request.playerName = named.playerName;
            request.serverBaselines = named.serverBaselines;
            const clips::MontageRecording found =
                clips::montage_read(GameLaunchSettings::load(), module_directory(), request);
            if (!found.ok) {
                responder.fail(found.error);
                return;
            }
            json::Value kills = json::Value::array();
            for (const clips::MontageKill& kill : found.kills) {
                json::Value row = json::Value::object();
                // Ticks are small enough to cross as numbers; sent as text all
                // the same, so the page hands back exactly what it was given.
                row.set("tick", std::to_string(kill.tick));
                row.set("round", kill.round);
                row.set("number", kill.number);
                row.set("of", kill.of);
                row.set("versus", kill.versus);
                row.set("time", kill.time);
                row.set("victim", kill.victim);
                row.set("weapon", kill.weapon);
                row.set("place", kill.place);
                row.set("headshot", kill.headshot);
                row.set("wallbang", kill.wallbang);
                row.set("smoke", kill.smoke);
                row.set("noscope", kill.noscope);
                row.set("blind", kill.blind);
                row.set("air", kill.air);
                kills.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("map", found.map);
            result.set("player", found.player);
            result.set("tickRate", found.tickRate);
            result.set("rounds", found.rounds);
            result.set("kills", std::move(kills));
            result.set("server", montage_server_recording(named.recording));
            responder.ok(std::move(result));
        });

    const auto montage_status_json = []() {
        const clips::MontageStatus status = clips::montage_status();
        json::Value result = json::Value::object();
        result.set("state", status.state);
        result.set("message", status.message);
        result.set("percent", static_cast<long long>(status.percent));
        result.set("made", static_cast<long long>(status.made));
        result.set("pieces", static_cast<long long>(status.pieces));
        result.set("folder", status.folder);
        // 29 Nov 2026: a preview, and which recording of a film list.
        // Between two recordings of a film list, the one just finished says
        // "done": the page is told the list is still going, so it keeps
        // following it and does not take the list as finished.
        if (clips::montage_queue_running() && (status.state == "done" || status.state == "failed")) {
            result.set("state", std::string("working"));
            result.set("message", std::string("Getting the next recording ready..."));
            result.set("percent", 0LL);
        }
        result.set("preview", status.preview);
        result.set("queueAt", static_cast<long long>(status.queueAt));
        result.set("queueOf", static_cast<long long>(status.queueOf));
        // 12 Dec 2026: not the page's own film list (a frag movie of one recording).
        result.set("solo", status.solo);
        return result;
    };

    // What the page sends, read once for one recording and for a film list
    // alike (29 Nov 2026). The kills, by their ticks as montage/read gave them.
    const auto montage_ticks_from = [](const json::Value& ticks) {
        std::vector<long long> out;
        for (const json::Value& tick : ticks.items()) {
            const std::string& text = tick.as_string();
            if (!text.empty() && text.size() <= 12 &&
                std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                out.push_back(std::atoll(text.c_str()));
            }
            if (out.size() >= 500) {
                break;
            }
        }
        return out;
    };
    // The player's own camera points: x, y, z, pitch, yaw each, as the
    // game's spec_pos command prints them. Up to 64. A point can go on to say
    // its tilt in degrees, its field of view (0 for the camera's own) and when
    // the camera is there, in seconds from the first point (below 0 for "not
    // said").
    const auto montage_points_from = [](const json::Value& points) {
        std::vector<clips::MontageCameraPoint> out;
        for (const json::Value& point : points.items()) {
            if (point.size() < 5 || out.size() >= 64) {
                continue;
            }
            clips::MontageCameraPoint one;
            one.x = point.items()[0].as_number(0.0);
            one.y = point.items()[1].as_number(0.0);
            one.z = point.items()[2].as_number(0.0);
            one.pitch = std::max(-89.0, std::min(89.0, point.items()[3].as_number(0.0)));
            one.yaw = point.items()[4].as_number(0.0);
            const auto sane = [](double value) { return value > -100000.0 && value < 100000.0; };
            if (point.size() >= 6) {
                one.roll = std::max(-180.0, std::min(180.0, point.items()[5].as_number(0.0)));
            }
            if (point.size() >= 7) {
                const double fov = point.items()[6].as_number(0.0);
                one.fov = fov > 0.0 ? std::max(5.0, std::min(90.0, fov)) : 0.0;
            }
            if (point.size() >= 8) {
                const double when = point.items()[7].as_number(-1.0);
                one.time = when >= 0.0 && when < 100000.0 ? when : -1.0;
            }
            if (sane(one.x) && sane(one.y) && sane(one.z) && sane(one.yaw)) {
                out.push_back(one);
            }
        }
        return out;
    };
    // The page's settings. Anything missing keeps its usual value, and
    // everything is brought inside what the filming can do by
    // clips::montage_checked.
    const auto montage_options_from = [](const json::Value& options) {
        clips::MontageOptions chosen;
        chosen.framesPerSecond = static_cast<int>(options["framesPerSecond"].as_integer(chosen.framesPerSecond));
        chosen.fieldOfView = static_cast<int>(options["fieldOfView"].as_integer(chosen.fieldOfView));
        chosen.hud = static_cast<int>(options["hud"].as_integer(chosen.hud));
        chosen.everyKill = options["everyKill"].as_bool(chosen.everyKill);
        chosen.crosshair = options["crosshair"].as_bool(chosen.crosshair);
        chosen.watermark = options["watermark"].as_bool(chosen.watermark);
        chosen.secondsBefore = options["secondsBefore"].as_number(chosen.secondsBefore);
        chosen.secondsAfter = options["secondsAfter"].as_number(chosen.secondsAfter);
        chosen.quality = static_cast<int>(options["quality"].as_integer(chosen.quality));
        // Later on 28 Nov 2026: the gun, the format, motion blur, the picture
        // size, the layers, and whose eyes or which camera.
        chosen.showGun = options["showGun"].as_bool(chosen.showGun);
        chosen.voiceChat = options["voiceChat"].as_bool(chosen.voiceChat); // 12 Dec 2026
        chosen.format = static_cast<int>(options["format"].as_integer(chosen.format));
        chosen.blur = static_cast<int>(options["blur"].as_integer(chosen.blur));
        chosen.height = static_cast<int>(options["height"].as_integer(chosen.height));
        chosen.layerDepth = options["layerDepth"].as_bool(chosen.layerDepth);
        chosen.layerNoPlayers = options["layerNoPlayers"].as_bool(chosen.layerNoPlayers);
        if (!options["view"].as_string().empty() && options["view"].as_string().size() <= 16) {
            chosen.view = options["view"].as_string();
        }
        chosen.cameraDistance = options["cameraDistance"].as_number(chosen.cameraDistance);
        chosen.cameraHeight = options["cameraHeight"].as_number(chosen.cameraHeight);
        chosen.cameraSweep = options["cameraSweep"].as_number(chosen.cameraSweep);
        chosen.cameraSide = static_cast<int>(options["cameraSide"].as_integer(chosen.cameraSide));
        // The evening of 28 Nov 2026: the camera saved for After Effects and
        // Blender, and the green screen and gun layers.
        chosen.cameraFiles = options["cameraFiles"].as_bool(chosen.cameraFiles);
        chosen.layerGreen = options["layerGreen"].as_bool(chosen.layerGreen);
        chosen.layerGun = options["layerGun"].as_bool(chosen.layerGun);
        chosen.layerXray = options["layerXray"].as_bool(chosen.layerXray);
        // 29 Nov 2026: the layers filmed in the game that is already open.
        chosen.sameGame = options["sameGame"].as_bool(chosen.sameGame);
        // 2 Dec 2026: one video per kill, per round, or a full montage.
        chosen.output = static_cast<int>(options["output"].as_integer(chosen.output));
        // 12 Dec 2026: "make and edit video" (output 3), and how the frag
        // movie is edited.
        chosen.movieLook = static_cast<int>(options["movieLook"].as_integer(chosen.movieLook));
        chosen.movieTempo = static_cast<int>(options["movieTempo"].as_integer(chosen.movieTempo));
        chosen.movieDepth = options["movieDepth"].as_bool(chosen.movieDepth);
        chosen.moviePlayers = options["moviePlayers"].as_bool(chosen.moviePlayers);
        chosen.movieSpeed = options["movieSpeed"].as_bool(chosen.movieSpeed);
        chosen.movieOrder = static_cast<int>(options["movieOrder"].as_integer(chosen.movieOrder));
        if (options["movieTitle"].as_string().size() <= 200) {
            chosen.movieTitle = options["movieTitle"].as_string();
        }
        chosen.movieEnding = options["movieEnding"].as_bool(chosen.movieEnding);
        // The evening of 12 Dec 2026: the player's own song (a file name in
        // cs_montage\_music, as montage/pick-music answered) and the cuts
        // to the victims' views. Only a plain file name is taken.
        {
            const std::string music = options["movieMusic"].as_string();
            if (music.size() <= 200 && music.find_first_of("/\\:") == std::string::npos &&
                music.find("..") == std::string::npos) {
                chosen.movieMusic = music;
            }
        }
        chosen.movieVictims = options["movieVictims"].as_bool(chosen.movieVictims);
        chosen.movieXray = options["movieXray"].as_bool(chosen.movieXray);
        // CHAMS (18 Dec 2026): the X-ray players' colours, only as #RRGGBB.
        const auto colour = [](const std::string& text, const std::string& otherwise) {
            if (text.size() != 7 || text[0] != '#') {
                return otherwise;
            }
            for (std::size_t i = 1; i < text.size(); ++i) {
                if (!std::isxdigit(static_cast<unsigned char>(text[i]))) {
                    return otherwise;
                }
            }
            return text;
        };
        chosen.movieXrayEnemy = colour(options["movieXrayEnemy"].as_string(), chosen.movieXrayEnemy);
        chosen.movieXrayTeam = colour(options["movieXrayTeam"].as_string(), chosen.movieXrayTeam);
        chosen.movieXrayAuto = options["movieXrayAuto"].as_bool(chosen.movieXrayAuto);
        return chosen;
    };
    // Supporter and above, and staff. Empty when allowed, otherwise why not.
    const auto montage_refusal = [&host]() -> std::string {
        const auto account = host.inventory().status();
        if (account.steamId64 == 0) {
            return "Still signing in. Try again in a moment.";
        }
        const ClipRule rule = ask_clip_rule(host, account.steamId64);
        if (!account.isAdmin && !rule.member) {
            return "The Montage Maker comes with the Supporter and Supporter+ memberships.";
        }
        return std::string();
    };

    // Films the picked kills, out of sight. Returns at once; the page then
    // follows montage/status.
    dispatcher.register_command("montage/film", Thread::Background,
        [&host, &game, montage_status_json, montage_server_recording, montage_ticks_from, montage_points_from,
         montage_options_from, montage_refusal](const json::Value& params, Responder responder) {
            const std::string refused = montage_refusal();
            if (!refused.empty()) {
                responder.fail(refused);
                return;
            }
            clips::Request named;
            std::string why;
            if (!clip_request_from_demo(host, params, named, why)) {
                responder.fail(why);
                return;
            }
            clips::MontageRequest request;
            request.recording = named.recording;
            request.steamId = named.steamId;
            request.playerName = named.playerName;
            request.serverBaselines = named.serverBaselines;
            request.serverRecording = montage_server_recording(named.recording);
            request.killTicks = montage_ticks_from(params["ticks"]);
            if (request.killTicks.empty()) {
                responder.fail("Pick at least one kill to film.");
                return;
            }
            request.options = montage_options_from(params["options"]);
            request.cameraPath = montage_points_from(params["options"]["cameraPath"]);
            // 29 Nov 2026: a quick preview of the same kills and view.
            request.preview = params["preview"].as_bool(false);
            if (request.options.output == 3 && !request.preview) {
                // 12 Dec 2026, "make and edit video": a frag movie is always
                // filmed as a film list, here a list of this one recording
                // (so more kills than one run can hold are filmed as several
                // runs, and the edit comes once everything is filmed).
                const std::string label =
                    params["label"].as_string().size() <= 80 ? params["label"].as_string() : std::string();
                std::vector<clips::MontageRequest> requests;
                requests.push_back(std::move(request));
                clips::montage_queue_start(game, host.state(), GameLaunchSettings::load(), module_directory(),
                                           std::move(requests), {label}, true);
                responder.ok(montage_status_json());
                return;
            }
            clips::montage_start(game, host.state(), GameLaunchSettings::load(), module_directory(), request);
            responder.ok(montage_status_json());
        });

    // THE FILM LIST (29 Nov 2026): several recordings, each with its own
    // kills, view and camera points, filmed one after another with the same
    // look. Returns at once; the page follows montage/status, which says
    // which recording of the list is being filmed.
    dispatcher.register_command("montage/film-list", Thread::Background,
        [&host, &game, montage_status_json, montage_server_recording, montage_ticks_from, montage_points_from,
         montage_options_from, montage_refusal](const json::Value& params, Responder responder) {
            const std::string refused = montage_refusal();
            if (!refused.empty()) {
                responder.fail(refused);
                return;
            }
            const clips::MontageOptions look = montage_options_from(params["options"]);
            std::vector<clips::MontageRequest> requests;
            std::vector<std::string> labels;
            std::vector<std::string> missing;
            for (const json::Value& item : params["items"].items()) {
                if (requests.size() >= 50) {
                    break;
                }
                json::Value named_params = json::Value::object();
                named_params.set("demo", item["demo"].as_string());
                clips::Request named;
                std::string why;
                const std::string label = item["label"].as_string().size() <= 80 ? item["label"].as_string() : std::string();
                if (!clip_request_from_demo(host, named_params, named, why)) {
                    missing.push_back((label.empty() ? item["demo"].as_string() : label) + " (" + why + ")");
                    continue;
                }
                clips::MontageRequest request;
                request.recording = named.recording;
                request.steamId = named.steamId;
                request.playerName = named.playerName;
                request.serverBaselines = named.serverBaselines;
                request.serverRecording = montage_server_recording(named.recording);
                request.killTicks = montage_ticks_from(item["ticks"]);
                if (request.killTicks.empty()) {
                    continue;
                }
                request.options = look;
                // Each recording's own view and camera points: a camera path
                // belongs to one map, and a recording from the player's own
                // game can only be filmed through their eyes.
                const std::string view = item["view"].as_string();
                request.options.view = request.serverRecording && !view.empty() && view.size() <= 16 ? view : "eyes";
                request.cameraPath = montage_points_from(item["cameraPath"]);
                requests.push_back(std::move(request));
                labels.push_back(label);
            }
            if (requests.empty()) {
                responder.fail(missing.empty() ? std::string("The film list has no kills in it.")
                                               : "None of the film list's recordings are on this PC any more.");
                return;
            }
            for (const std::string& gone : missing) {
                log_warn("core", "montage: left out of the film list: " + gone);
            }
            clips::montage_queue_start(game, host.state(), GameLaunchSettings::load(), module_directory(),
                                       std::move(requests), std::move(labels));
            responder.ok(montage_status_json());
        });

    // CAMERA POINTS FROM THE GAME (29 Nov 2026): a server recording opened in
    // the game, in front, with K and J bound to save and take back camera
    // points. montage/camera-status says when the game has closed and gives
    // the points.
    dispatcher.register_command("montage/camera-start", Thread::Background,
        [&host, &game, &matchmaking, montage_server_recording, montage_refusal](const json::Value& params,
                                                                                   Responder responder) {
            const std::string refused = montage_refusal();
            if (!refused.empty()) {
                responder.fail(refused);
                return;
            }
            const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
            if (snapshot.ready_check() || snapshot.phase == "veto" || snapshot.phase == "changing_map" ||
                snapshot.phase == "complete") {
                responder.fail("You are in a match right now. Set camera points once it is over.");
                return;
            }
            const GameLaunchSettings settings = GameLaunchSettings::load();
            const std::filesystem::path path = demos::demo_path(settings, params["demo"].as_string());
            if (path.empty()) {
                responder.fail("That recording is not on this PC any more.");
                return;
            }
            const demos::Header header = demos::read_header(path);
            if (!header.ok) {
                responder.fail("That file is not a match recording the game can play.");
                return;
            }
            if (!montage_server_recording(path)) {
                responder.fail("Camera points need a game server's recording: one from your own game only holds what "
                               "you saw.");
                return;
            }
            const InventoryManager::Status& account = host.inventory().status();
            const demos::Prepared prepared = demos::prepare_to_watch(
                settings, path, server_baselines_asker(host, account.steamId64, header.map, demos::ended_at(path)));
            if (!prepared.ok) {
                responder.fail(prepared.error);
                return;
            }
            std::string why;
            if (!clips::montage_camera_start(game, host.state(), settings, account.steamId64, prepared.playName, why)) {
                responder.fail(why);
                return;
            }
            const clips::MontageCameraSession session = clips::montage_camera_status();
            json::Value result = json::Value::object();
            result.set("state", session.state);
            result.set("message", session.message);
            result.set("points", json::Value::array());
            responder.ok(std::move(result));
        });
    dispatcher.register_command("montage/camera-status", Thread::Caller,
        [](const json::Value&, Responder responder) {
            const clips::MontageCameraSession session = clips::montage_camera_status();
            json::Value points = json::Value::array();
            for (const clips::MontageCameraPoint& point : session.points) {
                json::Value one = json::Value::array();
                for (const double value : {point.x, point.y, point.z, point.pitch, point.yaw}) {
                    one.push_back(json::Value(std::round(value * 10.0) / 10.0));
                }
                points.push_back(std::move(one));
            }
            json::Value result = json::Value::object();
            result.set("state", session.state);
            result.set("message", session.message);
            result.set("points", std::move(points));
            responder.ok(std::move(result));
        });

    // The latest preview's videos, and one opened in the PC's video player.
    dispatcher.register_command("montage/previews", Thread::Background,
        [](const json::Value&, Responder responder) {
            json::Value rows = json::Value::array();
            for (const clips::MontageFile& file : clips::montage_previews(GameLaunchSettings::load())) {
                json::Value row = json::Value::object();
                row.set("file", file.file);
                row.set("title", file.title);
                row.set("madeAt", file.madeAt);
                row.set("bytes", file.bytes);
                row.set("pictures", false);
                rows.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("files", std::move(rows));
            responder.ok(std::move(result));
        });
    dispatcher.register_command("montage/watch-preview", Thread::Background,
        [](const json::Value& params, Responder responder) {
            if (!clips::montage_watch_preview(GameLaunchSettings::load(), params["file"].as_string())) {
                responder.fail("That preview is not there any more. Make another one.");
                return;
            }
            responder.ok(json::Value::object());
        });

    dispatcher.register_command("montage/status", Thread::Caller,
        [montage_status_json](const json::Value&, Responder responder) { responder.ok(montage_status_json()); });

    // The finished footage on this PC, newest first.
    dispatcher.register_command("montage/list", Thread::Background,
        [](const json::Value&, Responder responder) {
            const GameLaunchSettings settings = GameLaunchSettings::load();
            json::Value list = json::Value::array();
            for (const clips::MontageFile& file : clips::montage_list(settings)) {
                json::Value row = json::Value::object();
                row.set("file", file.file);
                row.set("title", file.title);
                row.set("madeAt", file.madeAt);
                row.set("bytes", file.bytes);
                row.set("pictures", file.pictures);
                list.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("files", std::move(list));
            result.set("folder", clips::montage_folder(settings).u8string());
            // 12 Dec 2026: the last frag movie's filmed clips, when they are
            // still here to be edited again.
            const clips::MovieParts parts = clips::movie_parts(settings);
            json::Value movie = json::Value::object();
            movie.set("there", parts.there);
            movie.set("bytes", parts.bytes);
            movie.set("clips", static_cast<long long>(parts.clips));
            result.set("movie", std::move(movie));
            responder.ok(std::move(result));
        });

    // THE FRAG MOVIE (12 Dec 2026). montage/movie-again edits the last
    // movie's filmed clips again with the page's settings, without filming
    // anything; the page follows montage/status. montage/movie-clear deletes
    // those filmed clips.
    dispatcher.register_command("montage/movie-again", Thread::Background,
        [montage_status_json, montage_options_from, montage_refusal](const json::Value& params, Responder responder) {
            const std::string refused = montage_refusal();
            if (!refused.empty()) {
                responder.fail(refused);
                return;
            }
            clips::movie_again(GameLaunchSettings::load(), module_directory(), montage_options_from(params["options"]));
            responder.ok(montage_status_json());
        });
    // THE PLAYER'S OWN MUSIC (the evening of 12 Dec 2026). The window's own
    // file dialog picks a song (so the window's thread, as settings/browse-
    // path); the copy into cs_montage\_music and the finding of its beat
    // then run on a thread of their own, so the window is not held up.
    dispatcher.register_command("montage/pick-music", Thread::Caller,
        [&window, montage_refusal](const json::Value&, Responder responder) {
            const std::string chosen = window.browse_for_music();
            if (chosen.empty()) {
                json::Value result = json::Value::object();
                result.set("cancelled", true);
                responder.ok(std::move(result));
                return;
            }
            std::thread([responder, chosen, montage_refusal]() mutable {
                // Who may use the Montage Maker is asked off the window's
                // thread (it can go to the network).
                const std::string refused = montage_refusal();
                if (!refused.empty()) {
                    responder.fail(refused);
                    return;
                }
                clips::MusicPick pick;
                try {
                    pick = clips::montage_music_pick(GameLaunchSettings::load(), module_directory(),
                                                     std::filesystem::u8path(chosen));
                } catch (...) {
                    pick.message = "The song could not be read.";
                }
                if (!pick.ok) {
                    responder.fail(pick.message);
                    return;
                }
                json::Value result = json::Value::object();
                result.set("cancelled", false);
                result.set("file", pick.file);
                result.set("message", pick.message);
                result.set("seconds", pick.seconds);
                result.set("bpm", pick.bpm);
                responder.ok(std::move(result));
            }).detach();
        });
    dispatcher.register_command("montage/movie-clear", Thread::Background,
        [](const json::Value&, Responder responder) {
            if (!clips::movie_parts_remove(GameLaunchSettings::load())) {
                responder.fail("The filmed clips could not be deleted. If something is being filmed or edited, wait "
                               "for it to finish first.");
                return;
            }
            responder.ok(json::Value::object());
        });

    // Opens Windows' file window on the footage folder, with one piece of
    // footage picked out when `file` names one.
    dispatcher.register_command("montage/show", Thread::Background,
        [](const json::Value& params, Responder responder) {
            if (!clips::montage_show(GameLaunchSettings::load(), params["file"].as_string())) {
                responder.fail("The footage folder could not be opened.");
                return;
            }
            responder.ok(json::Value::object());
        });

    dispatcher.register_command("montage/delete", Thread::Background,
        [](const json::Value& params, Responder responder) {
            if (!clips::montage_remove(GameLaunchSettings::load(), params["file"].as_string())) {
                responder.fail("That footage could not be deleted. It may be open in another program.");
                return;
            }
            responder.ok(json::Value::object());
        });

    // "Open with": Windows' own window for picking the program to open one
    // video in, which is how footage is sent to an editing program.
    dispatcher.register_command("montage/open-with", Thread::Background,
        [](const json::Value& params, Responder responder) {
            if (!clips::montage_open_with(GameLaunchSettings::load(), params["file"].as_string())) {
                responder.fail("That footage could not be opened. It may have been moved or deleted.");
                return;
            }
            responder.ok(json::Value::object());
        });

    // -- the Montage page's server recordings (28 Nov 2026) -----------------
    const auto montage_demos_ask = [&host](const std::string& file, json::Value& answerOut, std::string& whyOut) {
        const video_upload::HostAccess access = video_host_access(host);
        if (access.base.empty() || access.steamId == 0) {
            whyOut = "Still signing in. Try again in a moment.";
            return false;
        }
        json::Value body = json::Value::object();
        body.set("steamId", std::to_string(access.steamId));
        body.set("token", access.identityToken);
        if (!file.empty()) {
            body.set("file", file);
        }
        const HttpResponse response =
            http_post_url(access.base + "/v1/stats/montage_demos", body.serialize(), 10000);
        std::string parseError;
        answerOut = response.success && response.statusCode == 200 ? json::parse(response.body, parseError)
                                                                   : json::Value();
        if (!parseError.empty() || !answerOut.is_object()) {
            whyOut = "Server recordings are not available from the host yet.";
            return false;
        }
        if (!answerOut["ok"].as_bool()) {
            const std::string said = answerOut["error"].as_string();
            // A host from before this was added does not know the request.
            whyOut = said.empty() || said.find("nknown") != std::string::npos
                         ? std::string("Server recordings are not available from the host yet.")
                         : said;
            return false;
        }
        return true;
    };
    const auto montage_download_json = []() {
        const DemoDownloadJob::Status status = DemoDownloadJob::instance().status();
        json::Value result = json::Value::object();
        result.set("key", status.key);
        result.set("state", std::string(demo_download_state_name(status.state)));
        result.set("percent", static_cast<long long>(status.percent));
        result.set("file", status.file);
        result.set("error", status.error);
        return result;
    };

    // The player's recent matches that the game servers have a recording of.
    // `here` says the recording is already in the game's csgo folder.
    dispatcher.register_command("montage/server-recordings", Thread::Background,
        [montage_demos_ask](const json::Value&, Responder responder) {
            json::Value answer;
            std::string why;
            if (!montage_demos_ask(std::string(), answer, why)) {
                responder.fail(why);
                return;
            }
            const std::filesystem::path csgo = demos::csgo_folder(GameLaunchSettings::load());
            json::Value rows = json::Value::array();
            for (const json::Value& demo : answer["demos"].items()) {
                const std::string file = demo["file"].as_string();
                const std::string local = server_demo_local_name(file);
                if (file.empty() || local.empty()) {
                    continue;
                }
                std::error_code ec;
                const std::filesystem::path saved = csgo / std::filesystem::u8path(local);
                const bool here = !csgo.empty() && std::filesystem::is_regular_file(saved, ec) &&
                                  std::filesystem::file_size(saved, ec) > 0 && !ec;
                json::Value row = json::Value::object();
                row.set("file", file);
                row.set("map", demo["map"].as_string());
                row.set("playedAt", demo["playedAt"].as_integer(0));
                row.set("here", here);
                rows.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("recordings", std::move(rows));
            responder.ok(std::move(result));
        });

    // Downloads one of them, in the background. The page then asks
    // montage/get-recording-status every second.
    dispatcher.register_command("montage/get-recording", Thread::Background,
        [montage_demos_ask, montage_download_json](const json::Value& params, Responder responder) {
            const std::string file = params["file"].as_string();
            const std::string local = server_demo_local_name(file);
            if (file.empty() || local.empty() || file.find('/') != std::string::npos ||
                file.find('\\') != std::string::npos) {
                responder.fail("That is not a recording name the game servers use.");
                return;
            }
            const std::filesystem::path csgo = demos::csgo_folder(GameLaunchSettings::load());
            if (csgo.empty()) {
                responder.fail("The launcher does not know where the game is installed yet. Start the game from "
                               "the launcher once, then try again.");
                return;
            }
            const std::string key = "montage|" + file;
            DemoDownloadJob& job = DemoDownloadJob::instance();
            if (job.busy_with_other(key)) {
                responder.fail("Another recording is downloading. Wait for it to finish first.");
                return;
            }
            const std::filesystem::path savePath = csgo / std::filesystem::u8path(local);
            std::error_code ec;
            if (std::filesystem::is_regular_file(savePath, ec) && std::filesystem::file_size(savePath, ec) > 0 &&
                !ec) {
                job.already_here(key, local);
            } else {
                json::Value answer;
                std::string why;
                if (!montage_demos_ask(file, answer, why)) {
                    responder.fail(why);
                    return;
                }
                const std::string url = answer["url"].as_string();
                if (url.empty()) {
                    responder.fail("The host did not send a download link.");
                    return;
                }
                job.start(key, url, savePath, local);
            }
            responder.ok(montage_download_json());
        });

    dispatcher.register_command("montage/get-recording-status", Thread::Caller,
        [montage_download_json](const json::Value&, Responder responder) { responder.ok(montage_download_json()); });
}

}  // namespace bridge
}  // namespace cs
