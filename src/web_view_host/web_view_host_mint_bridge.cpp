// ---------------------------------------------------------------------------
// The launcher's end of the game's requests: unboxing, contracts, store buys and gifts.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

namespace cs {

// Re-reads the configured executable and hands the derived paths to
// ClientState. Called at startup and again whenever settings/save-path or
// settings/browse-path changes it, so a player who points the launcher at
// the game does not have to restart it before their skins appear.
void WebViewHost::Impl::apply_game_sync_paths()
{
    const GameLaunchSettings settings = GameLaunchSettings::load();
    // M24: "a game is running" is answered by the game itself, over the
    // mint bridge (a GC pings at start and every ~30 s), OR by the process
    // this launcher started. The handle alone did not know about a game
    // that outlived a launcher restart, and that launcher then wrote every
    // host-minted row under a local id while the game held its own copy.
    host.wire_game_sync_paths(settings.executablePath, [this] {
        return game.running() || mintBridge.seconds_since_game_spoke() <= kGameHeartbeatSeconds;
    });
    start_mint_bridge();

    // The live score for Discord (10 Oct 2026). Tells the game, through
    // a cfg file in csgo\cfg, to post its score and the player's kills,
    // assists and deaths to this launcher. Done here because this runs
    // as soon as the game folder is known, which is always before the
    // launcher starts the game -- and the game only reads that file when
    // it starts. Not on a host: there is no player to show.
    if (!host_ui_mode() && !settings.executablePath.empty()) {
        game_state_feed::start(std::filesystem::u8path(settings.executablePath).parent_path());
    }
}

// The mint bridge (launcher end). Armed as soon as a game folder is known,
// because that is the folder the pairing file lives in and the game reads it at
// startup.
bool WebViewHost::Impl::translate_mint_item_ids(const std::string& body, std::string& translated,
                             std::string& errorOut, std::vector<long long>* consumedOut)
{
    translated.clear();
    errorOut.clear();
    if (consumedOut) {
        consumedOut->clear();
    }

    static const char* const kItemKeys[] = { "crate=", "input=", "gift=" };
    // M24: the game's uid for each item, one line per item in the same
    // order (`crate_uid=`, `input_uid=`, `gift_uid=`; empty when the game
    // holds no uid for it). Consumed here -- the host never sees them --
    // and replaced by `<key>_name=` lines carrying the launcher's name for
    // the row it resolved, which the host checks against the row it
    // loads: a translation that lands on the wrong row is refused there,
    // not rolled.
    static const char* const kUidKeys[] = { "crate_uid=", "input_uid=", "gift_uid=" };

    // Collected in order, translated in one pass, then written back in the
    // same order -- so a request naming ten contract inputs keeps them in
    // the order the player picked.
    std::vector<unsigned long long> fileKeys;
    std::vector<std::string> uids;
    std::vector<std::string> lines;
    std::vector<int> keyIndexForLine;
    std::vector<std::string> keyWordForLine;

    std::size_t start = 0;
    while (start < body.size()) {
        std::size_t end = body.find('\n', start);
        if (end == std::string::npos) {
            end = body.size();
        }
        std::string line = body.substr(start, end - start);
        start = end + 1;
        if (line.empty()) {
            continue;
        }

        bool uidLine = false;
        for (const char* key : kUidKeys) {
            const std::size_t keyLength = std::strlen(key);
            if (line.rfind(key, 0) == 0) {
                uids.push_back(line.substr(keyLength));
                uidLine = true;
                break;
            }
        }
        if (uidLine) {
            continue;
        }

        int index = -1;
        std::string keyWord;
        for (const char* key : kItemKeys) {
            const std::size_t keyLength = std::strlen(key);
            if (line.rfind(key, 0) == 0) {
                index = static_cast<int>(fileKeys.size());
                fileKeys.push_back(
                    std::strtoull(line.c_str() + keyLength, nullptr, 10));
                keyWord = std::string(key, keyLength - 1);
                // Keep the KEY, drop the value: it is rewritten below.
                line = std::string(key);
                break;
            }
        }

        lines.push_back(std::move(line));
        keyIndexForLine.push_back(index);
        keyWordForLine.push_back(keyWord);
    }

    if (fileKeys.empty()) {
        // A store purchase names no items at all -- it spends money. Pass
        // the body through unchanged rather than treating it as malformed.
        translated = body;
        return true;
    }

    std::vector<long long> dbItemIds;
    std::vector<std::string> names;
    if (!host.state().db_item_ids_for_gc_keys(fileKeys, dbItemIds, errorOut,
                                              uids.size() == fileKeys.size() ? &uids : nullptr,
                                              &names)) {
        return false;
    }
    if (consumedOut) {
        *consumedOut = dbItemIds;  // every named item is an INPUT the host consumes
    }

    for (std::size_t i = 0; i < lines.size(); ++i) {
        translated += lines[i];
        if (keyIndexForLine[i] >= 0) {
            const int index = keyIndexForLine[i];
            translated += std::to_string(dbItemIds[index]);
            translated += '\n';
            translated += keyWordForLine[i] + "_name=" +
                          (index < static_cast<int>(names.size()) ? names[index] : std::string());
        }
        translated += '\n';
    }
    return true;
}

// Starts answering the game's questions.
void WebViewHost::Impl::start_mint_bridge()
{
    const std::filesystem::path gcFolder = host.state().gc_folder();
    if (gcFolder.empty()) {
        return;  // no game folder yet; nothing to pair with
    }
    if (mintBridge.running() && mintBridgeFolder == gcFolder) {
        mintBridge.ensure_pairing_file();
        return;
    }
    mintBridge.stop();
    mintBridgeFolder = gcFolder;

    std::string error;
    const bool started = mintBridge.start(
        [this](const std::string& action, const std::string& body,
               std::vector<std::string>& responseLines, std::string& forwardError) {
            // ---- where the time goes --------------------------------
            //
            // Three segments, timed separately, because they fail slow for
            // completely different reasons and the fix for each is
            // different: `translate` is a blocking hop onto the window
            // thread, so it measures contention with the 1s import tick;
            // `host` is a database transaction on this machine or a full
            // TCP+TLS handshake plus a POST from a player's; `adopt` is now
            // memory only, and should be ~0 -- if it is not, the deferred
            // write did not take.
            //
            // One line per mint, at debug level. The point is to stop
            // guessing which of the three is the one worth optimising.
            using Clock = std::chrono::steady_clock;
            const auto mintStart = Clock::now();
            const auto elapsed_ms = [](Clock::time_point from, Clock::time_point to) {
                return std::chrono::duration_cast<std::chrono::milliseconds>(to - from).count();
            };

            // ---- "ping": the game saying it is here (M24) ------------
            //
            // No body, no host, nothing adopted. MintBridgeHost has already
            // stamped the time the game spoke; this only has to answer.
            //
            // Also the GC asking whether anyone is listening. It used to
            // fall through to mint_request, which answers "not a mint
            // action" -- so every ping was logged as `mint timing: ping
            // REFUSED` every 30 s, the GC logged a notice not delivered for
            // each, and (M34) the outbox never drained on a ping because
            // the exchange was never "ok". (This block used to appear
            // twice; the second copy could never run.)
            if (action == "ping") {
                responseLines = { "ok=1" };
                return true;
            }

            // ---- "voucher_refresh": a game server is holding this
            // player's skins back (10 Nov 2026) --------------------------
            //
            // The server has no voucher that covers the items the game is
            // showing, so it holds them back and the player plays on
            // default skins. The voucher used to come only with the next
            // inventory change or the half-hourly refresh. Now the version
            // poll is woken at once and asks the host for a fresh voucher;
            // a new one rewrites inventory.txt, the game sends it, and the
            // server puts the skins back.
            if (action == "voucher_refresh") {
                host.inventory().request_voucher_refresh();
                socialNudged.store(true);
                socialWake.notify_all();
                debug_log("voucher_refresh: a game server asked for a fresh inventory voucher; asking the host now");
                responseLines = { "ok=1" };
                return true;
            }

            // ---- "game_stats": the in-game stats screen (4 Oct 2026) --
            //
            // The game's CS:GO Project Stats screen asks the GC for
            // the player's matches; the GC asks here; this asks the host
            // (GET /v1/stats/game_stats) and hands the lines straight
            // back. Nothing is minted, consumed or adopted, and nothing
            // touches the launcher's own state, so there is no hop onto
            // the state thread. The player is always the one signed in
            // here: the game cannot ask for somebody else's.
            if (action == "game_stats") {
                const unsigned long long steamId = host.inventory().identity_snapshot().steamId64;
                const std::string serviceUrl = host.inventory().configured_service_url();
                const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
                if (steamId == 0 || base.empty()) {
                    forwardError = "the launcher is not signed in to a host";
                    return false;
                }
                const HttpResponse response =
                    http_get_url(base + "/v1/stats/game_stats?steamId=" + std::to_string(steamId), 5000);
                if (!response.success || response.statusCode != 200 || response.body.rfind("ok=1", 0) != 0) {
                    debug_log("game stats: the host did not send the stats (status " +
                              std::to_string(response.statusCode) + ")");
                    forwardError = "the host did not send the stats";
                    return false;
                }
                std::size_t start = 0;
                while (start < response.body.size()) {
                    std::size_t end = response.body.find('\n', start);
                    if (end == std::string::npos) {
                        end = response.body.size();
                    }
                    std::string line = response.body.substr(start, end - start);
                    start = end + 1;
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    // The after-match coach (2 Nov 2026): in the player's
                    // language, as the "Q" lines the stats screen shows.
                    if (line.rfind("COACH\t", 0) == 0) {
                        const std::size_t mapEnd = line.find('\t', 6);
                        if (mapEnd != std::string::npos) {
                            for (std::string& coachLine :
                                 coach_game_lines(line.substr(6, mapEnd - 6), line.substr(mapEnd + 1))) {
                                responseLines.push_back(std::move(coachLine));
                            }
                        }
                        continue;
                    }
                    if (!line.empty()) {
                        responseLines.push_back(std::move(line));
                    }
                }
                // 22 Dec 2026: the personal coach for the newest map, asked for
                // as the signed-in player (POST /v1/stats/coach). Only when the
                // host says this player's access is open; otherwise the stats
                // screen simply has no coach lines.
                {
                    const auto identity = host.inventory().service_identity();
                    if (identity.steamId64 == steamId && !identity.identityToken.empty()) {
                        cs::json::Value ask = cs::json::Value::object();
                        ask.set("steamId", std::to_string(steamId));
                        ask.set("token", identity.identityToken);
                        const HttpResponse coachResponse = http_post_url(base + "/v1/stats/coach", ask.serialize(), 5000);
                        std::string coachError;
                        const cs::json::Value coachAnswer =
                            coachResponse.success && coachResponse.statusCode == 200
                                ? cs::json::parse(coachResponse.body, coachError)
                                : cs::json::Value();
                        if (coachError.empty() && coachAnswer["access"].as_string() == "open" &&
                            coachAnswer["coach"].is_object()) {
                            for (std::string& coachLine : coach_game_lines(coachAnswer["map"].as_string(),
                                                                           coachAnswer["coach"].serialize())) {
                                responseLines.push_back(std::move(coachLine));
                            }
                        }
                    }
                }
                debug_log("game stats: sent the game " + std::to_string(responseLines.size()) + " lines in " +
                          std::to_string(elapsed_ms(mintStart, Clock::now())) + "ms");
                return true;
            }

            // ---- XP, ranks, reports, commends, Case Watch --------
            //
            // 2 Nov 2026. The game's own screens for these (the XP bar and
            // end of match XP, the rating shown in menus and on the
            // scoreboard, Report and Commend on the scoreboard, and the
            // Overwatch panel, now Case Watch) ask the GC; the GC asks
            // here; this asks the host as the signed-in player
            // (InventoryManager::progression_request). Nothing is minted.
            //
            // watch_get also starts getting the case's anonymous recording
            // ready as csgo\cs_watch\case_<id>.dem (WatchEvidenceJob), and
            // watch_progress says how that is going without asking the
            // host. The GC shows the game the case's state; the Watch
            // tab's Case Watch page plays the file (8 Dec 2026).
            // ---- Looking to Play in the game (2 Nov 2026) -----------
            //
            // The game's Looking to Play button (the antenna on the main
            // menu's left bar) and its Looking to Play list in the friends
            // panel now use the launcher's "looking for group" list on
            // the host, so players in the game and players in the
            // launcher see each other. The GC turns the game's messages
            // into these four (gc_lfp.cpp):
            //   lfp_register    mode=competitive|wingman   go on the list
            //   lfp_unregister                             come off it
            //   lfp_search      the list, one line per player:
            //                   "L", Steam id, mode, rating, country
            //   lfp_invite      target=<Steam id>   the game's invite
            //                   button: a launcher party invite
            // Nothing is minted and nothing touches the launcher's state.
            if (action == "lfp_register" || action == "lfp_unregister" || action == "lfp_search" ||
                action == "lfp_invite") {
                const auto body_value = [&body](const std::string& key) {
                    std::size_t start = 0;
                    while (start < body.size()) {
                        std::size_t end = body.find('\n', start);
                        if (end == std::string::npos) {
                            end = body.size();
                        }
                        std::string line = body.substr(start, end - start);
                        start = end + 1;
                        if (!line.empty() && line.back() == '\r') {
                            line.pop_back();
                        }
                        if (line.size() > key.size() && line.compare(0, key.size(), key) == 0 &&
                            line[key.size()] == '=') {
                            return line.substr(key.size() + 1);
                        }
                    }
                    return std::string();
                };
                mmproto::Fields values;
                std::string error;
                if (action == "lfp_register") {
                    const std::string mode = body_value("mode") == "wingman" ? "wingman" : "competitive";
                    if (!matchmaking.raw_post("lfg_post", "mode=" + mode + "\nmaps=\nsource=game\n", values, error)) {
                        forwardError = error.empty() ? std::string("the host did not answer") : error;
                        return false;
                    }
                    gameLookingToPlay = true;
                    log_info("matchmaking", "Looking to Play: the game put this player on the list (" + mode + ")");
                    responseLines = { "ok=1" };
                    return true;
                }
                if (action == "lfp_unregister") {
                    gameLookingToPlay = false;
                    if (!matchmaking.raw_post("lfg_remove", std::string(), values, error)) {
                        forwardError = error.empty() ? std::string("the host did not answer") : error;
                        return false;
                    }
                    log_info("matchmaking", "Looking to Play: the game took this player off the list");
                    responseLines = { "ok=1" };
                    return true;
                }
                if (action == "lfp_invite") {
                    const std::string targetText = body_value("target");
                    const unsigned long long target = std::strtoull(targetText.c_str(), nullptr, 10);
                    if (target == 0) {
                        forwardError = "that player could not be identified";
                        return false;
                    }
                    // The name is the backend's, looked up by Steam id,
                    // the same way the launcher's own Invite button does.
                    std::string persona;
                    std::vector<std::pair<unsigned long long, std::string>> found;
                    std::string ignored;
                    if (host.inventory().search_players(std::to_string(target), found, ignored)) {
                        for (const auto& player : found) {
                            if (player.first == target) {
                                persona = player.second;
                                break;
                            }
                        }
                    }
                    std::replace(persona.begin(), persona.end(), '\n', ' ');
                    std::replace(persona.begin(), persona.end(), '\r', ' ');
                    if (!matchmaking.post("party_invite",
                                          "targetId=" + std::to_string(target) + "\ntargetName=" + persona + "\n",
                                          error)) {
                        forwardError = error.empty() ? std::string("the invite was not sent") : error;
                        return false;
                    }
                    log_info("matchmaking", "Looking to Play: the game invited " + std::to_string(target) +
                                                " to this player's party");
                    responseLines = { "ok=1" };
                    return true;
                }
                // lfp_search
                if (!matchmaking.raw_post("lfg_list", std::string(), values, error)) {
                    forwardError = error.empty() ? std::string("the host did not answer") : error;
                    return false;
                }
                responseLines.push_back("ok=1");
                const auto found = values.find("lfgCount");
                const int count = found == values.end() ? 0 : std::atoi(found->second.c_str());
                for (int i = 0; i < count && i < 50; ++i) {
                    const auto row = values.find("lfg" + std::to_string(i));
                    if (row == values.end()) {
                        continue;
                    }
                    const std::vector<std::string> parts = mmproto::split(row->second, '\t');
                    if (parts.size() < 7 || parts[0].empty()) {
                        continue;
                    }
                    // Someone already in a party is not offered to the
                    // game: its invite button is for players on their own.
                    if (std::atoi(parts[6].c_str()) > 1) {
                        continue;
                    }
                    const std::string rating = parts.size() > 7 ? parts[7] : std::string("0");
                    const std::string country = parts.size() > 8 ? parts[8] : std::string();
                    responseLines.push_back("L\t" + parts[0] + "\t" + parts[4] + "\t" + rating + "\t" + country);
                }
                return true;
            }

            // ---- Honour duels from the scoreboard (2 Nov 2026) --------
            //
            // The scoreboard's player menu (GC/tools/pbin_duel.py) and the
            // GC (gc_duel.cpp) send two things here:
            //   duel_out   text=c<Steam id>  challenge that player
            //              text=a<duel id>   accept their challenge
            //   duel_poll  what is waiting: "in=" the challenge for this
            //              player (steam id|duel id|name), and "tell="
            //              lines the game says in chat once.
            // Both go to the host's /v1/duel route as the signed-in player.
            if (action == "duel_out" || action == "duel_poll") {
                static std::mutex toldMutex;
                static std::set<std::string> told;  // what the game has already said
                DuelClient client(host);
                if (action == "duel_out") {
                    std::string text;
                    std::size_t start = 0;
                    while (start < body.size()) {
                        std::size_t end = body.find('\n', start);
                        if (end == std::string::npos) end = body.size();
                        const std::string line = body.substr(start, end - start);
                        start = end + 1;
                        if (line.rfind("text=", 0) == 0) text = line.substr(5);
                    }
                    while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) text.pop_back();
                    json::Value params = json::Value::object();
                    std::string command;
                    if (text.size() > 1 && text[0] == 'c') {
                        command = "challenge";
                        params.set("target", text.substr(1));
                        params.set("map", "random");
                        params.set("weapon", "ak47");
                    } else if (text.size() > 1 && text[0] == 'a') {
                        command = "accept";
                        params.set("duelId", text.substr(1));
                    } else {
                        forwardError = "that button was not understood";
                        return false;
                    }
                    const DuelClient::Reply reply = client.call(command, params);
                    if (!reply.ok) {
                        forwardError = reply.error.empty() ? std::string("the host refused it") : reply.error;
                        return false;
                    }
                    log_info("duel", "the game's scoreboard sent an honour duel " + command);
                    responseLines = { "ok=1" };
                    return true;
                }
                // duel_poll
                const DuelClient::Reply reply = client.call("state", json::Value::object());
                if (!reply.ok) {
                    forwardError = reply.error.empty() ? std::string("the host did not answer") : reply.error;
                    return false;
                }
                const auto clean = [](std::string text) {
                    for (char& c : text) {
                        if (c == '\n' || c == '\r' || c == '|') c = ' ';
                    }
                    return text;
                };
                responseLines.push_back("ok=1");
                std::string in;
                std::lock_guard<std::mutex> toldLock(toldMutex);
                if (told.size() > 500) told.clear();
                for (const json::Value& duel : reply.result["incoming"].items()) {
                    const std::string id = duel["id"].as_string();
                    if (in.empty()) {
                        in = clean(duel["opponentId"].as_string()) + "|" + clean(id) + "|" +
                             clean(duel["opponentName"].as_string());
                    }
                    if (told.insert("in:" + id).second) {
                        responseLines.push_back(
                            "tell=" + clean(duel["opponentName"].as_string()) + " challenged you to an honour duel (" +
                            clean(duel["weaponName"].as_string()) + " in " + clean(duel["mapName"].as_string()) +
                            "). Click their name on the scoreboard and press Accept, or accept in the launcher.");
                    }
                }
                const json::Value& active = reply.result["active"];
                if (active.is_object()) {
                    const std::string id = active["id"].as_string();
                    const std::string status = active["status"].as_string();
                    if (status == "warmup" && !active["youJoined"].as_bool(false) &&
                        told.insert("ready:" + id).second) {
                        responseLines.push_back("tell=Your honour duel server is ready. Press Join the duel in the "
                                                "launcher when you are free.");
                    }
                }
                const json::Value& last = reply.result["last"];
                if (last.is_object() && last["status"].as_string() == "done" &&
                    told.insert("done:" + last["id"].as_string()).second) {
                    const std::string result = last["result"].as_string();
                    const std::string score = std::to_string(last["scoreYou"].as_integer(0)) + " to " +
                                              std::to_string(last["scoreThem"].as_integer(0));
                    responseLines.push_back("tell=Honour duel against " + clean(last["opponentName"].as_string()) +
                                            (result == "won" ? ": you won " : result == "lost" ? ": you lost " : ": a draw, ") +
                                            score + ".");
                }
                responseLines.push_back("in=" + in);
                return true;
            }

            // ---- The game's Case Watch panel (8 Dec 2026) -------
            //
            // GC/tools/pbin_watch.py and GC/gc_progress.cpp (WatchTick).
            //   demo_list  the player's recordings for the panel's Your
            //              Matches list, newest first:
            //              D<tab>file<tab>map<tab>played at<tab>seconds
            //              <tab>bytes<tab>flags (o own, g server, w
            //              still being recorded). At most 30.
            //   demo_play  file=<one of those>: played in this game with
            //              the Demos page's safety steps.
            if (action == "demo_list") {
                const std::vector<demos::DemoFile> files = demos::list(GameLaunchSettings::load());
                responseLines.push_back("ok=1");
                int shown = 0;
                for (const demos::DemoFile& file : files) {
                    if (shown >= 30) break;
                    if (file.file.find_first_of("\t\r\n|") != std::string::npos) continue;
                    std::string flags;
                    if (file.own) flags += 'o';
                    if (file.gotv) flags += 'g';
                    if (file.writing) flags += 'w';
                    responseLines.push_back("D\t" + file.file + "\t" + file.map + "\t" + std::to_string(file.playedAt) +
                                            "\t" + std::to_string(static_cast<long long>(file.seconds)) + "\t" +
                                            std::to_string(file.bytes) + "\t" + flags);
                    ++shown;
                }
                debug_log("progress: demo_list sent the game " + std::to_string(shown) + " of " +
                          std::to_string(files.size()) + " recordings");
                return true;
            }
            if (action == "demo_play") {
                std::string file;
                std::size_t start = 0;
                while (start < body.size()) {
                    std::size_t end = body.find('\n', start);
                    if (end == std::string::npos) end = body.size();
                    const std::string line = body.substr(start, end - start);
                    start = end + 1;
                    if (line.rfind("file=", 0) == 0) file = line.substr(5);
                }
                while (!file.empty() && (file.back() == '\r' || file.back() == ' ')) file.pop_back();
                std::string message;
                if (!play_recording_in_open_game(host, game, matchmaking, file, message)) {
                    forwardError = message;
                    return false;
                }
                responseLines = { "ok=1", "message=" + message };
                return true;
            }

            if (InventoryManager::is_progression_action(action) || action == "watch_progress") {
                const std::filesystem::path gameRoot = host.state().gc_folder().parent_path();
                const unsigned long long steamId = host.inventory().identity_snapshot().steamId64;
                const auto add_job_lines = [&](std::vector<std::string>& lines) {
                    const WatchEvidenceJob::Status job = WatchEvidenceJob::instance().status();
                    lines.push_back("prepCase=" + std::to_string(job.caseId));
                    lines.push_back(std::string("ready=") +
                                    (job.state == WatchEvidenceJob::State::Ready ? "1" : "0"));
                    lines.push_back("percent=" + std::to_string(job.percent));
                    // 8 Dec 2026: the game plays the case from the Watch
                    // tab with playdemo, so it needs the file's name; and
                    // "preparing" while the box makes the anonymous copy.
                    if (job.state == WatchEvidenceJob::State::Ready && !job.file.empty()) {
                        lines.push_back("prepFile=" + job.file);
                    }
                    if (job.preparing) {
                        lines.push_back("preparing=1");
                    }
                    if (job.state == WatchEvidenceJob::State::Failed) {
                        std::string why = job.error.empty() ? std::string("the recording could not be got") : job.error;
                        std::replace(why.begin(), why.end(), '\n', ' ');
                        lines.push_back("prepError=" + why);
                    }
                };
                if (action == "watch_progress") {
                    // 7 Dec 2026: the case's recording is not on the game
                    // servers any more. Tell the host once, so it hands
                    // the case back and the next ask gets a different one
                    // (two reviewers finding it gone closes the case).
                    if (const std::uint64_t goneCase = WatchEvidenceJob::instance().take_gone_case(); goneCase != 0) {
                        std::vector<std::string> goneLines;
                        std::string goneError;
                        const bool told = host.inventory().progression_request(
                            "watch_verdict", "case=" + std::to_string(goneCase) + "\ngone=1\n", goneLines, goneError);
                        debug_log("progress: Case Watch case " + std::to_string(goneCase) +
                                  " recording is gone; " + (told ? std::string("told the host") : "host not told: " + goneError));
                    }
                    add_job_lines(responseLines);
                    return true;
                }
                std::string forward = body;
                if (action == "ingame_report") {
                    // The live lobby, so the report is filed against the map
                    // being played and its recording can become a case.
                    const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
                    if (!snapshot.lobbyId.empty()) {
                        if (!forward.empty() && forward.back() != '\n') {
                            forward += '\n';
                        }
                        forward += "lobby=" + snapshot.lobbyId + "\n";
                    }
                }
                std::vector<std::string> lines;
                std::string error;
                if (!host.inventory().progression_request(action, forward, lines, error)) {
                    forwardError = error.empty() ? std::string("the host did not answer") : error;
                    return false;
                }
                if (action == "watch_get") {
                    std::string caseText, demo, whyNone;
                    for (const std::string& line : lines) {
                        if (line.rfind("case=", 0) == 0) caseText = line.substr(5);
                        if (line.rfind("demo=", 0) == 0) demo = line.substr(5);
                        if (line.rfind("why=", 0) == 0) whyNone = line.substr(4);
                    }
                    const unsigned long long caseId = std::strtoull(caseText.c_str(), nullptr, 10);
                    // 10 Dec 2026: the log said a case was asked for but
                    // never what came back, so "no case" had no reason.
                    debug_log(caseId != 0 ? "progress: the host gave Case Watch case " + std::to_string(caseId)
                                          : "progress: no Case Watch case (" +
                                                (whyNone.empty() ? std::string("no reason given") : whyNone) + ")");
                    if (caseId != 0) {
                        WatchEvidenceJob::instance().start(caseId, static_cast<std::uint32_t>(steamId & 0xFFFFFFFFULL),
                                                           demo, gameRoot);
                    }
                    add_job_lines(lines);
                }
                if (action == "watch_verdict") {
                    WatchEvidenceJob::instance().finish(gameRoot);
                }
                responseLines = std::move(lines);
                debug_log("progress: " + action + " answered in " +
                          std::to_string(elapsed_ms(mintStart, Clock::now())) + "ms");
                return true;
            }

            // ---- "consume": the game destroyed an item itself -------
            //
            // M21 (2026-09-06). A sticker applied, a name tag used, an
            // item deleted in-game: the GC destroys the item and, since
            // M19, the launcher no longer reads its absence from the next
            // inventory.txt as a removal -- so it kept the row's item and
            // handed it back to the game three files later. The GC now
            // says so over this bridge (ClientGC::ReportConsumed), and
            // this is the only path from that notice to the host's
            // `delete` action, which is the only path a row leaves by.
            //
            // Not a mint: no uid, no host roll, no items back. Translate
            // the file keys the way a mint's inputs are translated, ask
            // the host to delete, then drop the launcher's copies.
            if (action == "consume") {
                std::vector<unsigned long long> fileKeys;
                std::string reason;
                std::size_t start = 0;
                while (start < body.size()) {
                    std::size_t end = body.find('\n', start);
                    if (end == std::string::npos) {
                        end = body.size();
                    }
                    const std::string line = body.substr(start, end - start);
                    start = end + 1;
                    if (line.rfind("item=", 0) == 0) {
                        const unsigned long long key = std::strtoull(line.c_str() + 5, nullptr, 10);
                        if (key != 0) {
                            fileKeys.push_back(key);
                        }
                    } else if (line.rfind("reason=", 0) == 0) {
                        reason = line.substr(7);
                    }
                }
                if (fileKeys.empty()) {
                    forwardError = "consume notice named no item";
                    return false;
                }
                std::vector<long long> dbItemIds;
                std::string translateError;
                bool translatedOk = false;
                if (!run_on_state_thread([this, &fileKeys, &dbItemIds, &translateError, &translatedOk] {
                        translatedOk = host.state().db_item_ids_for_gc_keys(fileKeys, dbItemIds, translateError);
                    })) {
                    forwardError = "the launcher is busy; the notice will be retried";
                    return false;  // the GC's retry-if-sent rule re-sends the notice
                }
                if (!translatedOk) {
                    // An item the launcher holds no row for. The game has
                    // destroyed it regardless, and an unbacked item absent
                    // from the file is dropped by the sync on its own; there
                    // is nothing to tell the host.
                    debug_log("consume (" + reason + "): nothing to tell the host - " + translateError);
                    responseLines = { "ok=1", "deleted=0" };
                    return true;
                }
                int deleted = 0;
                std::string deleteError;
                if (!host.inventory().delete_items(dbItemIds, reason, deleted, deleteError)) {
                    // The host kept the row (a trade reservation, or it is
                    // not live). The launcher keeps its copy too, and the
                    // game gets it back on the next rewrite -- host wins.
                    debug_log("consume (" + reason + "): the host refused to delete " +
                              std::to_string(dbItemIds.size()) + " item(s): " + deleteError);
                    forwardError = deleteError;
                    return false;
                }
                run_on_state_thread([this, dbItemIds] {
                    if (host.state().remove_host_consumed(dbItemIds) > 0) {
                        queue_deferred_persist();
                    }
                });
                if (bridge) {
                    bridge->emit("inventory.changed");
                }
                debug_log("consume (" + reason + "): host deleted " + std::to_string(deleted) +
                          " item(s) in " + std::to_string(elapsed_ms(mintStart, Clock::now())) + "ms");
                responseLines = { "ok=1", "deleted=" + std::to_string(deleted) };
                return true;
            }

            // ---- the mint journal (M40) --------------------------------
            //
            // The game gives up waiting after a few seconds and re-sends;
            // a player who was told "could not be opened" clicks the case
            // again. Both used to reach the translate below AFTER the
            // first request had already consumed the case here, and were
            // refused with "one of those items is not in your inventory"
            // -- a refusal that repeated on every click until the game and
            // the launcher were both restarted. The journal answers those
            // copies with the result the host already gave instead.
            // 10 Nov 2026: an Armory buy or a pass claim from the game holds
            // the save and the pass refresh until the buying stops (see
            // armoryHoldUntilMs). Set again when the answer is in.
            const bool armoryMint = action == "mint_op_redeem" || action == "mint_pass_claim";
            if (armoryMint) {
                armoryHoldUntilMs.store(pass_link_now_ms() + kArmoryHoldMs);
            }

            const bool journaled = action.rfind("mint_", 0) == 0;
            const MintJournal::Keys journalKeys =
                journaled ? MintJournal::keys_for(host.inventory().status().steamId64, action, body)
                          : MintJournal::Keys{};
            std::uint64_t journalTicket = 0;
            if (journaled) {
                MintJournal::Claim claim =
                    mintJournal.begin(journalKeys, std::chrono::milliseconds(kMintJournalWaitMs));
                if (claim.outcome == MintJournal::Outcome::Replay) {
                    log_info("mint", action + ": answered again from the journal - the game had not "
                                              "received the first answer");
                    responseLines = std::move(claim.lines);
                    return true;
                }
                if (claim.outcome == MintJournal::Outcome::StillRunning) {
                    log_warn("mint", action + ": an earlier copy of this request is still at the host");
                    forwardError = "the launcher is still finishing your last request for that item - "
                                   "wait a few seconds and try again";
                    return false;
                }
                journalTicket = claim.ticket;
            }
            // Exactly one of complete() or abandon() for the ticket,
            // whichever way this function leaves.
            struct JournalGuard {
                MintJournal& journal;
                std::uint64_t ticket;
                bool completed = false;
                ~JournalGuard()
                {
                    if (ticket != 0 && !completed) {
                        journal.abandon(ticket);
                    }
                }
            } journalGuard{ mintJournal, journalTicket };

            // ---- file keys -> database ids, HERE ----------------------
            //
            // The game speaks inventory.txt file keys; the host speaks
            // database ids. The launcher is the only party that holds both
            // (plus its own local id), so it is the only party that can
            // translate -- see ClientState::db_item_ids_for_gc_keys for
            // what went wrong when the host tried.
            //
            // Marshalled onto the state thread because it reads the
            // signed-in player's inventory, and this runs on a bridge
            // worker.
            std::string translated;
            bool translatedOk = false;
            std::vector<long long> consumed;
            if (!run_on_state_thread([this, &body, &translated, &translatedOk, &forwardError, &consumed] {
                    translatedOk =
                        translate_mint_item_ids(body, translated, forwardError, &consumed);
                })) {
                // M24: nothing was sent to the host, so nothing was
                // consumed; the player can simply try again.
                forwardError = "the launcher is busy right now - nothing was consumed, try again";
                return false;
            }
            const auto afterTranslate = Clock::now();
            if (!translatedOk) {
                // M40: the inputs are gone from this launcher. If a mint
                // that finished here is what consumed them, the game is
                // asking about a result it never received -- give it that
                // result, and it removes the case and shows the item.
                std::vector<std::string> earlier;
                if (journaled && mintJournal.replay_for_inputs(journalKeys, earlier)) {
                    log_info("mint", action + ": those items were already used by a mint the game "
                                              "never heard back from; sending it that result");
                    responseLines = std::move(earlier);
                    return true;
                }
                return false;
            }

            bool hostAnswered = host.inventory().mint_request(action, translated, responseLines, forwardError);
            if (!hostAnswered && armoryMint && responseLines.empty()) {
                // 10 Nov 2026: no answer from the host at all (the
                // connection failed or timed out), as opposed to a refusal,
                // which always comes with the host's own lines. The host
                // may have done the buy all the same. The same request again
                // is safe -- an Armory buy carries its uid, which the host
                // answers with the first attempt's item, and a tier is given
                // once whatever is asked (pass_claims) -- so it is sent once
                // more when there is time left before the game stops waiting
                // (mint_timeout_ms, 20 s); otherwise, and if that fails the
                // same way, the game is told the outcome is UNKNOWN, so it
                // says "taking longer than usual, if it went through the item
                // follows" instead of "nothing was redeemed".
                const long long firstMs = elapsed_ms(mintStart, Clock::now());
                if (firstMs < 7000) {
                    log_warn("mint", action + ": the host did not answer (" + forwardError +
                                         ") - asking once more with the same key");
                    responseLines.clear();
                    forwardError.clear();
                    hostAnswered = host.inventory().mint_request(action, translated, responseLines, forwardError);
                }
                if (!hostAnswered && responseLines.empty()) {
                    // MintBridgeHost::serve turns this prefix into the
                    // answer's unknown=1 line (mint_bridge_host.cpp).
                    forwardError = std::string("outcome-unknown: ") +
                                   (forwardError.empty() ? std::string("the host did not answer") : forwardError);
                }
            }
            if (armoryMint) {
                armoryHoldUntilMs.store(pass_link_now_ms() + kArmoryHoldMs);
            }
            if (!hostAnswered) {
                debug_log("mint timing: " + action + " REFUSED after " +
                          std::to_string(elapsed_ms(mintStart, Clock::now())) + "ms (translate " +
                          std::to_string(elapsed_ms(mintStart, afterTranslate)) + "ms)");
                return false;
            }
            const auto afterHost = Clock::now();

            // The host's answer carries the item in BOTH forms. The ITEM
            // lines are ours; the GCITEM lines belong to the game and are
            // passed through untouched by the bridge.
            std::vector<InventoryItem> minted;
            for (const std::string& line : responseLines) {
                InventoryItem item;
                if (line.rfind("ITEM\t", 0) == 0 &&
                    InventoryManager::parse_service_item_line(line, item)) {
                    minted.push_back(std::move(item));
                }
            }
            if (!minted.empty() || !consumed.empty()) {
                const bool adoptRan = run_on_state_thread([this, minted, consumed] {
                    // The inputs the host consumed leave the launcher now
                    // (M21): the sync no longer infers a consume from the
                    // game's file, so this is where a spent crate goes.
                    const int gone = host.state().remove_host_consumed(consumed);
                    // persistNow = false: the disk write is deferred so the
                    // game is answered first. The adopt itself is still
                    // synchronous and still happens before this function
                    // returns, which is the ordering the echo fix needs.
                    const bool adopted =
                        !minted.empty() && host.state().adopt_host_minted_items(minted, /*persistNow=*/false);
                    if (adopted || gone > 0) {
                        // The deferred persist raises the backend push
                        // itself (persist_state's hook); raising one here
                        // too made every unbox snapshot and push twice.
                        queue_deferred_persist();
                    }
                });
                if (!adoptRan) {
                    // M24: the host minted and the game will write the
                    // item with its uid; the next load re-unites the row
                    // by client_uid (apply_db_inventory). Nothing is lost,
                    // but the grid is a load behind -- say so.
                    debug_log("mint: the window thread did not adopt " + std::to_string(minted.size()) +
                              " minted item(s) in time; the next load will");
                }
                if (bridge) {
                    bridge->emit("inventory.changed");
                }
            }

            // M40: recorded only now, after the adopt, so a copy that was
            // waiting for this answer never reaches the game before the
            // launcher holds the item.
            if (journalTicket != 0) {
                mintJournal.complete(journalTicket, responseLines);
                journalGuard.completed = true;
            }
            // The Season Pass (6 Nov 2026): a pass drop claimed or an
            // Armory buy made in game moved Stars and claimed tiers; the
            // game set them from this answer already, and inventory.txt
            // follows here so the next file it reads agrees.
            // 10 Nov 2026: asked once the buying stops (pass_link_tick), not
            // after every buy of a Buy 10 -- the game already has the new
            // numbers from this answer.
            if (armoryMint) {
                passLinkAfterArmory.store(true);
            }

            const auto done = Clock::now();
            // Phase 0 (M24): the host hop split into the wait for the
            // launcher's own backend mutex and the round trip proper
            // (the `net` line adjacent to this one splits the trip
            // further into send / first-byte / read), and the push count
            // since the previous mint -- two per unbox is the expected
            // shape; a third is Phase 2's first target.
            const InventoryManager::MintTiming hostTiming = host.inventory().last_mint_timing();
            const InventoryManager::SavePushStats pushes = host.inventory().save_push_stats();
            debug_log("mint timing: " + action +
                      " total " + std::to_string(elapsed_ms(mintStart, done)) + "ms" +
                      " (translate " + std::to_string(elapsed_ms(mintStart, afterTranslate)) + "ms" +
                      ", host " + std::to_string(elapsed_ms(afterTranslate, afterHost)) + "ms" +
                      " = mutex-wait " + std::to_string(hostTiming.mutexWaitMs) +
                      " + call " + std::to_string(hostTiming.callMs) +
                      ", adopt " + std::to_string(elapsed_ms(afterHost, done)) + "ms)" +
                      " pushes-since-previous-mint=" + std::to_string(pushes.betweenLastTwoMints) +
                      " (" + std::to_string(minted.size()) + " minted, " +
                      std::to_string(consumed.size()) + " consumed)");
            return true;
        },
        gcFolder, error);

    if (!started) {
        // Not fatal to the launcher, fatal to MINTING: the game will say
        // so on the first case somebody tries to open.
        debug_log("Mint bridge: could not start (" + error +
                  ") - unboxing, contracts, store purchases and gifts will fail in game.");
    }
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
