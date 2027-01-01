// ---------------------------------------------------------------------------
// The Settings page and the launcher's sounds: "settings/...", "sound/...", "inventory/reconnect".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "csgo_project/interp_choice.hpp"

namespace cs {
namespace bridge {

namespace {

// -- the game's own UI sounds (20 Oct 2026) -----------------------------------
//
// The launcher plays CS:GO's menu sounds -- the tile rollover, the button
// press, the case reveal by grade, the trade-up contract's typing and seal --
// read from the player's OWN install, the same way the 3D preview reads its
// models. Nothing of Valve's ships with the launcher: the first time a sound
// is asked for it is copied out of pak01 into the launcher's cache folder
// (%LOCALAPPDATA%\CSGO Project\game_sounds) and played from there by the
// sound thread (SoundPlayer::play_file). An install without the file, or no
// game path in Settings, is simply silent.
//
// The page asks by event name, never by path, so a page can never make the
// launcher read an arbitrary file out of the game.
struct GameUiSound {
    const char* id;
    const char* vpkPath;
};

constexpr GameUiSound kGameUiSounds[] = {
    { "tile-hover", "sound/ui/panorama/itemtile_plastic_rollover_15.wav" },
    { "nav-hover", "sound/ui/panorama/mainmenu_rollover_01.wav" },
    { "press", "sound/ui/panorama/generic_press_01.wav" },
    { "tab", "sound/ui/panorama/submenu_dropdown_option_select_01.wav" },
    { "select", "sound/ui/panorama/inventory_item_select_01.wav" },
    { "dialog", "sound/ui/panorama/popup_reveal_01.wav" },
    { "new-item", "sound/ui/panorama/inventory_new_item_01.wav" },
    { "unlock", "sound/ui/panorama/case_unlock_01.wav" },
    { "reel-tick", "sound/ui/csgo_ui_crate_item_scroll.wav" },
    // The case reveal. Panorama plays these one grade "up" from their names
    // (popup_capability_decodable.js): Mil-Spec and below sound "rare".
    { "reveal-milspec", "sound/ui/panorama/case_reveal_rare_01.wav" },
    { "reveal-restricted", "sound/ui/panorama/case_reveal_mythical_01.wav" },
    { "reveal-classified", "sound/ui/panorama/case_reveal_legendary_01.wav" },
    { "reveal-covert", "sound/ui/panorama/case_reveal_ancient_01.wav" },
    // End-of-match drops, by grade.
    { "drop-consumer", "sound/ui/panorama/case_awarded_0_common_01.wav" },
    { "drop-industrial", "sound/ui/panorama/case_awarded_1_uncommon_01.wav" },
    { "drop-milspec", "sound/ui/panorama/case_awarded_2_rare_01.wav" },
    { "drop-restricted", "sound/ui/panorama/case_awarded_3_mythical_01.wav" },
    { "drop-classified", "sound/ui/panorama/case_awarded_4_legendary_01.wav" },
    { "drop-covert", "sound/ui/panorama/case_awarded_5_ancient_01.wav" },
    { "contract-seal", "sound/ui/csgo_ui_contract_seal.wav" },
    { "contract-type-1", "sound/ui/csgo_ui_contract_type1.wav" },
    { "contract-type-2", "sound/ui/csgo_ui_contract_type2.wav" },
    { "contract-type-3", "sound/ui/csgo_ui_contract_type3.wav" },
    { "contract-type-4", "sound/ui/csgo_ui_contract_type4.wav" },
    { "contract-type-5", "sound/ui/csgo_ui_contract_type5.wav" },
    { "contract-type-6", "sound/ui/csgo_ui_contract_type6.wav" },
    { "contract-type-7", "sound/ui/csgo_ui_contract_type7.wav" },
    { "contract-type-8", "sound/ui/csgo_ui_contract_type8.wav" },
    { "contract-type-9", "sound/ui/csgo_ui_contract_type9.wav" },
    { "contract-type-10", "sound/ui/csgo_ui_contract_type10.wav" },
};

const char* game_ui_sound_path(const std::string& id)
{
    for (const GameUiSound& sound : kGameUiSounds) {
        if (id == sound.id) {
            return sound.vpkPath;
        }
    }
    return nullptr;
}

/**
 * The cached copy of one game sound, extracting it on first use. Empty (with
 * `error` set) when the id is unknown, no game path is set, or the install
 * does not carry the file. Thread-safe: bridge workers call this.
 */
std::filesystem::path game_ui_sound_file(const std::string& id, std::string& error)
{
    const char* vpkPath = game_ui_sound_path(id);
    if (vpkPath == nullptr) {
        error = "Unknown sound: " + id;
        return {};
    }
    static std::mutex mutex;
    static source::GameFiles files;
    static std::filesystem::path openedFor;
    std::lock_guard<std::mutex> lock(mutex);

    const std::filesystem::path cacheDir = ItemPreviewService::cache_directory().parent_path() / "game_sounds";
    std::string leaf = vpkPath;
    leaf = leaf.substr(leaf.find_last_of('/') + 1);
    const std::filesystem::path cached = cacheDir / utf8_to_wide(leaf);
    std::error_code ec;
    if (std::filesystem::is_regular_file(cached, ec) && std::filesystem::file_size(cached, ec) > 0) {
        return cached;
    }

    const GameLaunchSettings settings = GameLaunchSettings::load();
    const std::filesystem::path executable(utf8_to_wide(trim_copy(settings.executablePath)));
    if (executable.empty()) {
        error = "No game path is set.";
        return {};
    }
    if (!files.is_open() || openedFor != executable) {
        const std::filesystem::path gameDir = executable.parent_path();
        std::filesystem::path content;
        for (const std::filesystem::path& candidate : {gameDir / "csgo", gameDir, gameDir.parent_path() / "csgo"}) {
            if (std::filesystem::is_regular_file(candidate / "pak01_dir.vpk", ec)) {
                content = candidate;
                break;
            }
        }
        std::string why;
        if (content.empty() || !files.open(content, why)) {
            error = content.empty() ? "pak01_dir.vpk was not found next to the game." : "Could not read the game's files: " + why;
            return {};
        }
        openedFor = executable;
    }
    const std::optional<source::Bytes> data = files.read(vpkPath);
    if (!data || data->empty()) {
        error = std::string("The game has no ") + vpkPath;
        return {};
    }
    std::filesystem::create_directories(cacheDir, ec);
    const std::filesystem::path partial = cached.wstring() + L".part";
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data->data()), static_cast<std::streamsize>(data->size()));
        if (!out) {
            error = "Could not write " + path_to_utf8(partial);
            return {};
        }
    }
    std::filesystem::rename(partial, cached, ec);
    if (ec) {
        error = "Could not write " + path_to_utf8(cached);
        return {};
    }
    return cached;
}

}  // namespace

// Registers the commands for the settings.
void register_settings_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;
    GameProcess& game = context.game;
    MatchmakingSession& matchmaking = context.matchmaking;
    SoundPlayer& sounds = context.sounds;
    SessionOps& session = context.session;

    // -- settings -----------------------------------------------------------
    //
    // csgo_project_controller.cfg, which both front ends read through
    // read_launcher_config and now write through write_launcher_config. That
    // second half is what makes this safe: the classic launcher rewrote the
    // whole file from its own members, and a web host that did the same would
    // have dropped every key it does not model -- chain launch, the inventory
    // currency -- the first time somebody moved the volume slider.
    //
    // The language panel IS here now. It used to be absent with the note that
    // "this interface is English until it is translated" -- it is translated,
    // it reads the same tools/i18n_catalog.json the classic client's strings
    // are generated from, and the two therefore cannot drift.
    //
    // Language and currency are stored in the same controller config the
    // classic client already writes `language` into, so a player who sets it
    // in one front end sees it in the other.

    dispatcher.register_command("settings/get", Thread::Background,
        [&sounds, &host](const json::Value&, Responder responder) {
            const std::map<std::string, std::string> config =
                read_launcher_config(controller_config_path());
            const auto value_of = [&config](const char* key) -> std::string {
                const auto found = config.find(key);
                return found == config.end() ? std::string() : found->second;
            };

            json::Value result = json::Value::object();
            // The game the launcher will actually start: found beside the
            // launcher when it is there (see GameLaunchSettings::load), the
            // configured one otherwise.
            const GameLaunchSettings effective = GameLaunchSettings::load();
            result.set("executablePath", effective.executableAuto ? effective.executablePath
                                                                  : value_of("executable"));
            result.set("executableAuto", effective.executableAuto);
            // The required flags are never in the editable value, and are
            // stripped on read as well as on save -- a config written before
            // that rule existed still has them baked into args=.
            result.set("launchArgs", strip_default_launch_args(value_of("args")));
            result.set("requiredArgs", std::string(kDefaultLaunchArgs));
            result.set("soundVolume", sounds.volume_percent());
            result.set("soundEnabled", sounds.enabled());
            // False when Windows has no sound output device at all.
            result.set("soundDevice", sound_output_device_count() > 0);
            const std::string bridge = value_of("steam_bridge_enabled");
            result.set("steamBridge", bridge.empty() || bridge == "1");
            // Whether the in-game inventory tile shows each skin's float.
            result.set("itemFloats", value_of("tile_floats") == "1");
            // Which in-game buy menu: the new grid unless turned off.
            result.set("buyGrid", value_of("buy_grid") != "0");
            // On unless turned off; see GameLaunchSettings::lockCursor.
            result.set("lockCursor", value_of("lock_cursor") != "0");
            // The in-game watermark; both on unless turned off. See
            // GameLaunchSettings::watermark.
            result.set("watermark", value_of("watermark") != "0");
            result.set("watermarkAlways", value_of("watermark_always") != "0");
            // Local match recordings; on unless turned off. See
            // GameLaunchSettings::recordMatches.
            result.set("recordMatches", value_of("record_matches") != "0");
            // "My connection is bad: smoother players", off unless turned on.
            // ownInterp: the player's autoexec sets its own, kept while it is on.
            result.set("smoothPlayers", value_of("smooth_players") == "1");
            result.set("ownInterp", interp_choice::read_own_settings(effective.executablePath).any());
            // Closing the launcher keeps it running in the system tray; on
            // unless turned off (14 Nov 2026). See settings/close-to-tray.
            result.set("closeToTray", value_of("close_to_tray") != "0");
            // Open the game when a match is found and join as soon as the
            // server is ready; on unless turned off (18 Nov 2026).
            result.set("fastJoin", value_of("fast_join") != "0");
            // The "come and play" card; on unless turned off (18 Nov 2026).
            result.set("idleNudge", value_of("idle_nudge") != "0");
            // Language and currency.
            //
            // Empty in the config means "not chosen", which is NOT the same as
            // "English" -- the difference is whether the launcher should keep
            // following the machine's settings or honour a choice. Both the
            // stored value and the machine default cross the bridge, so the
            // page can show which is in effect and offer "follow my system"
            // as a real option rather than as a synonym for one language.
            result.set("language", value_of("language"));
            result.set("currency", value_of("currency"));
            result.set("systemLanguage", default_language_code());
            result.set("systemCurrency", default_currency_code());
            responder.ok(std::move(result));
        });

    /**
     * Sets the language, the currency, or both.
     *
     * An EMPTY string means "follow the system", and is stored as empty rather
     * than resolved to the current machine default -- so a player who moves
     * country, or changes their Windows language, keeps following it. Resolving
     * it at save time would freeze whatever was true on the day they clicked.
     *
     * Written to the same controller config the classic client reads its
     * `language` from, so the choice follows the player between front ends.
     */
    dispatcher.register_command("settings/locale", Thread::Background,
        [&dispatcher](const json::Value& params, Responder responder) {
            std::map<std::string, std::string> changes;
            if (params["language"].is_string()) {
                changes["language"] = trim_copy(params["language"].as_string());
            }
            if (params["currency"].is_string()) {
                changes["currency"] = trim_copy(params["currency"].as_string());
            }
            if (changes.empty()) {
                responder.fail("Nothing to change.");
                return;
            }
            // 7 Oct 2026: a language or currency code is a few letters, digits
            // or hyphens (or empty, for "use the PC's own"). Anything else
            // did not come from the settings page.
            for (const auto& change : changes) {
                const std::string& code = change.second;
                const bool plain = code.size() <= 16 &&
                                   std::all_of(code.begin(), code.end(), [](unsigned char c) {
                                       return std::isalnum(c) != 0 || c == '-' || c == '_';
                                   });
                if (!plain) {
                    responder.fail("That is not a language or currency the launcher knows.");
                    return;
                }
            }
            if (!write_launcher_config(changes)) {
                responder.fail("The settings file could not be written.");
                return;
            }

            json::Value result = json::Value::object();
            result.set("language", changes.count("language") ? changes["language"] : std::string());
            result.set("currency", changes.count("currency") ? changes["currency"] : std::string());
            result.set("systemLanguage", default_language_code());
            result.set("systemCurrency", default_currency_code());
            result.set("message", "Saved.");
            responder.ok(std::move(result));

            // A currency change rewrites EVERY money string this bridge has
            // ever sent -- the wallet in the header, the shelf, an offer's
            // cash, a season payout. None of those pages can convert what they
            // are already holding, because the conversion is native and the
            // string is finished; the only correct move is to ask again.
            //
            // Language does not need this: every translated string is resolved
            // on the page from the catalog, so the render that follows setState
            // is already right.
            if (changes.count("currency") != 0) {
                dispatcher.emit("settings.changed");
            }
        });

    // The live preview under the launch-options field: what the game will
    // actually be started with, and what Save would correct.
    //
    // Computed natively for the same reason pretty_map_name is: this is the
    // command line, and a preview derived separately in TypeScript is a
    // promise the launcher has not made.
    dispatcher.register_command("settings/preview-args", Thread::Caller,
        [](const json::Value& params, Responder responder) {
            std::vector<std::string> notes;
            const std::string cleaned =
                normalize_launch_args(strip_default_launch_args(params["args"].as_string()), &notes);
            std::string line = kDefaultLaunchArgs;
            if (!cleaned.empty()) {
                line += " " + cleaned;
            }
            // Always 128 tick (2 Dec 2026), as GameLaunchSettings::effective_args adds.
            line += " -tickrate 128 ";
            line += kPostLaunchCommands;
            // The in-game UI switches ride on the same line, so the preview
            // is the command line and not most of it.
            line += " " + GameLaunchSettings::load().ui_commands();
            json::Value corrections = json::Value::array();
            for (const std::string& note : notes) {
                corrections.push_back(note);
            }
            json::Value result = json::Value::object();
            result.set("commandLine", line);
            result.set("corrections", std::move(corrections));
            responder.ok(std::move(result));
        });

    // 4.1: Thread::Caller, not Background. This reaches
    // wire_game_sync_paths -> set_gc_inventory_path, which writes
    // gcInventoryPath_, the baseline flags and the nonce -- unsynchronised
    // ClientState members -- and on a pool worker it did so concurrently with
    // every Caller command and, now, with the one-second import tick. Its
    // sibling settings/browse-path has always done the same work on Caller,
    // which is what the split was: the modal dialog, not the config write.
    // Nothing here blocks: a config write and a path rebind.
    dispatcher.register_command("settings/save-path", Thread::Caller,
        [&host, &game](const json::Value& params, Responder responder) {
            const std::string path = trim_copy(params["path"].as_string());
            // 7 Oct 2026: it has to at least be the path of a program (.exe)
            // of a sensible length. The page is not trusted to hand over
            // anything it likes as "the game".
            const bool looksLikeProgram =
                path.size() >= 5 && path.size() <= 1000 &&
                lower_copy(path.substr(path.size() - 4)) == ".exe" &&
                path.find_first_of("\"<>|*?") == std::string::npos;
            if (path.empty() || !looksLikeProgram) {
                responder.fail("Enter a valid path to CSGO Project.exe.");
                return;
            }
            if (!write_launcher_config({ { "executable", path } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            // The classic handler calls update_game_sync_path() here, and so
            // does this: without it ClientState keeps writing the GC inventory
            // into the OLD game folder until the launcher is restarted.
            host.wire_game_sync_paths(path, [&game] { return game.running(); });
            json::Value result = json::Value::object();
            result.set("path", path);
            result.set("message", "Saved executable path for game launch.");
            responder.ok(std::move(result));
        });

    // Thread::Caller: GetOpenFileNameW is modal and runs its own message loop,
    // so it belongs to the thread that owns the window.
    dispatcher.register_command("settings/browse-path", Thread::Caller,
        [&window, &host, &game](const json::Value&, Responder responder) {
            const std::string chosen = window.browse_for_executable();
            json::Value result = json::Value::object();
            if (chosen.empty()) {
                // Cancelling is not a failure, and reporting it as one puts a
                // warning on screen for a decision the player just made.
                result.set("cancelled", true);
                result.set("path", std::string());
                result.set("message", std::string());
                responder.ok(std::move(result));
                return;
            }
            if (!write_launcher_config({ { "executable", chosen } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            host.wire_game_sync_paths(chosen, [&game] { return game.running(); });
            result.set("cancelled", false);
            result.set("path", chosen);
            result.set("message", "Executable selected and saved.");
            responder.ok(std::move(result));
        });

    dispatcher.register_command("settings/save-args", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const std::string typed = params["args"].as_string();
            const std::string stripped = strip_default_launch_args(typed);
            const bool droppedRequired = stripped != trim_copy(typed);
            std::vector<std::string> notes;
            const std::string cleaned = normalize_launch_args(stripped, &notes);
            // 7 Oct 2026: a sensible limit. Windows itself stops a command
            // line at about 8,000 characters and the game needs room for its
            // own options.
            if (cleaned.size() > 4000) {
                responder.fail("Those launch options are too long. Shorten them and save again.");
                return;
            }
            if (!write_launcher_config({ { "args", cleaned } })) {
                responder.fail("The settings file could not be written.");
                return;
            }

            // The classic handler's four messages, in its order of priority:
            // a correction leads, then the removal of the required flags,
            // then cleared, then plain success.
            std::string message;
            if (!notes.empty()) {
                message = "Saved, with a correction: " + notes.front() + ".";
            } else if (droppedRequired) {
                message = "Saved. The required options are added automatically, "
                          "so they were removed from your list.";
            } else if (cleaned.empty()) {
                message = "Launch options cleared - the game starts with the required options only.";
            } else {
                message = "Saved CS:GO launch options.";
            }
            json::Value result = json::Value::object();
            result.set("args", cleaned);
            result.set("message", message);
            responder.ok(std::move(result));
        });

    // Volume and mute in one command, because the page changes them together
    // and the file is rewritten either way. Absent fields are left alone.
    dispatcher.register_command("settings/sound", Thread::Background,
        [&sounds](const json::Value& params, Responder responder) {
            std::map<std::string, std::string> changes;
            // Whether the AUDIO DEVICE took the new level, as distinct from
            // whether we stored it. These used to be the same thing as far as
            // this handler could tell, because SoundPlayer discarded the MCI
            // error -- so a device that refuses `setaudio volume` reported a
            // cheerful success and played at the old level forever.
            bool volumeApplied = true;
            if (params["volume"].is_number()) {
                const int percent = static_cast<int>(params["volume"].as_integer(0));
                volumeApplied = sounds.set_volume_percent(percent);
                changes["sound_volume"] = std::to_string(sounds.volume_percent());
            }
            if (params["enabled"].is_bool()) {
                sounds.set_enabled(params["enabled"].as_bool());
                changes["sound_enabled"] = sounds.enabled() ? "1" : "0";
            }
            if (changes.empty()) {
                responder.fail("Nothing to change.");
                return;
            }
            if (!write_launcher_config(changes)) {
                responder.fail("The settings file could not be written.");
                return;
            }
            json::Value result = json::Value::object();
            result.set("volume", sounds.volume_percent());
            result.set("enabled", sounds.enabled());
            result.set("volumeApplied", volumeApplied);
            // Not a failure: the setting IS saved, and every clip re-asserts
            // the level as it plays (see SoundPlayer::play), so the next sound
            // is very likely to be correct even when this call was refused.
            // Saying so is better than either lying or failing the command.
            result.set("message",
                       !volumeApplied
                           ? "Volume saved, but this machine's audio device refused to change level."
                       : sounds.enabled() ? "Launcher sounds on."
                                          : "Launcher sounds muted.");
            responder.ok(std::move(result));
        });

    dispatcher.register_command("settings/sound-test", Thread::Caller,
        [&sounds](const json::Value&, Responder responder) {
            // The classic handler refuses with a reason rather than playing
            // nothing and letting the player wonder whether the clip is
            // missing or the volume is down.
            if (!sounds.enabled()) {
                responder.fail("Sounds are muted - unmute to hear the test.");
                return;
            }
            if (sounds.volume_percent() <= 0) {
                responder.fail("Volume is at 0% - drag the bar up to hear the test.");
                return;
            }
            sounds.play(SoundId::Notification);
            responder.ok();
        });

    // Play or stop a named launcher sound (see SoundPlayer). MatchAcceptGate
    // drives both: it starts the ready-check countdown clip when the accept
    // prompt appears and STOPS it the instant everyone accepts, so the
    // countdown can never sound under the match-found sting. An unknown id is a
    // no-op rather than an error -- a front end asking for a clip this build
    // does not carry should fall silent, not fail.
    dispatcher.register_command("sound/play", Thread::Caller,
        [&sounds](const json::Value& params, Responder responder) {
            const std::string id = params["id"].as_string();
            if (id == "accept-timer") sounds.play(SoundId::AcceptCountdown);
            else if (id == "match-found") sounds.play(SoundId::MatchFound);
            else if (id == "click") sounds.play(SoundId::Click);
            else if (id == "message") sounds.play(SoundId::Message);
            else if (id == "notification") sounds.play(SoundId::Notification);
            else if (id == "queue-warning") sounds.play(SoundId::QueueWarning);
            responder.ok();
        });

    /**
     * One of the game's own UI sounds, by event name (20 Oct 2026). See
     * game_ui_sound_file above. Background: the first call for a sound reads
     * it out of pak01, which is file I/O the window thread must not wait on.
     * A sound that cannot be found answers "ok" with played=false, because a
     * missing click is never something to show the player.
     */
    dispatcher.register_command("sound/play-game", Thread::Background,
        [&sounds](const json::Value& params, Responder responder) {
            const std::string id = params["id"].as_string();
            std::string error;
            const std::filesystem::path file = game_ui_sound_file(id, error);
            json::Value result = json::Value::object();
            if (file.empty()) {
                result.set("played", false);
                result.set("reason", error);
            } else {
                sounds.play_file(id, file);
                result.set("played", true);
            }
            responder.ok(std::move(result));
        });

    dispatcher.register_command("sound/stop", Thread::Caller,
        [&sounds](const json::Value& params, Responder responder) {
            const std::string id = params["id"].as_string();
            if (id == "accept-timer") sounds.stop(SoundId::AcceptCountdown);
            else if (id == "match-found") sounds.stop(SoundId::MatchFound);
            else if (id == "click") sounds.stop(SoundId::Click);
            else if (id == "message") sounds.stop(SoundId::Message);
            else if (id == "notification") sounds.stop(SoundId::Notification);
            else if (id == "queue-warning") sounds.stop(SoundId::QueueWarning);
            responder.ok();
        });

    // -- inventory service --------------------------------------------------

    /**
     * Re-runs the backend connection.
     *
     * Diagnostics could report that the inventory service was unreachable and
     * offer nothing to do about it: the only way back was to restart the
     * launcher, which also throws away the session, the party and the queue.
     * connect_backend() is idempotent and already does the whole job -- pick
     * the mode, dial it, set status_ -- so reconnecting is calling it again.
     *
     * Thread::Background is a requirement, not a preference: connect_backend()
     * opens a socket and can block for seconds, and the header says so.
     *
     * The answer describes the state AFTER the attempt rather than merely
     * saying "done", so the page can show connected-or-failed without a second
     * round trip. client.status-changed is emitted regardless, because every
     * other view of the backend state is now stale either way.
     */
    dispatcher.register_command("inventory/reconnect", Thread::Background,
        [&host, &dispatcher](const json::Value&, Responder responder) {
            host.inventory().connect_backend();
            const auto& status = host.inventory().status();

            json::Value result = json::Value::object();
            result.set("connected", status.databaseConnected && status.schemaReady);
            result.set("backendMode", backend_mode_name(status.backendMode));
            // Already scrubbed of the service address -- see the note in
            // InventoryManager::connect_backend.
            result.set("message", status.message);
            responder.ok(std::move(result));

            dispatcher.emit("client.status-changed");
            // The reconnect may have adopted a different inventory (a local
            // one before, the authoritative one now), so anything reading
            // items or the wallet has to look again.
            dispatcher.emit("inventory.changed");
        });

    // 12 Oct 2026: the in-game switches below (floats, buy menu, watermark,
    // match recordings) used to reach the game only when it was started.
    // Since the launcher keeps the game open between matches, a player could
    // flip one and never see it change. Each now also hands the new values to
    // a game that is already open (GameProcess::apply_settings_to_open_game),
    // and the answer says which happened: "now", "next" (no game open) or
    // "restart" (a game is open that the launcher cannot reach).
    // Copied into each command, not referred to: it has to outlive this
    // function.
    const auto apply_to_open_game = [&host, &game]() -> GameSettingsApplied {
        const PlayerProfile* player = host.state().current_player();
        return game.apply_settings_to_open_game(GameLaunchSettings::load(),
                                                player != nullptr ? player->username : std::string());
    };
    const auto applied_message = [](GameSettingsApplied applied, const char* nextStart) -> std::string {
        switch (applied) {
        case GameSettingsApplied::Now:
            return "Changed in your open game straight away.";
        case GameSettingsApplied::RestartNeeded:
            return "Saved. Your game is open but the launcher could not reach it, so close the game and "
                   "start it again from the launcher to see the change.";
        case GameSettingsApplied::NextStart:
            break;
        }
        return nextStart;
    };

    /**
     * Whether the in-game inventory writes each skin's float on its tile.
     *
     * Stored in the controller config and handed to the game at launch as a
     * cvar (see kTileFloatCvar); the tile script reads it live, so a running
     * game picks the change up the next time it is started.
     */
    dispatcher.register_command("settings/item-floats", Thread::Background,
        [apply_to_open_game, applied_message](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(false);
            if (!write_launcher_config({ { "tile_floats", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            const GameSettingsApplied applied = apply_to_open_game();
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("applied", settings_applied_name(applied));
            result.set("message", applied_message(applied, enabled
                ? "Floats will show on items in game from the next launch."
                : "Floats hidden on items in game from the next launch."));
            responder.ok(std::move(result));
        });

    /**
     * "My connection is bad: smoother players" (the owner, Q263; interp_choice.hpp).
     * Only this command writes the choice, the launcher never does by itself.
     * The answer always says "from the next launch": the game refuses the
     * change while the player is in a team on a server, and an open game may
     * be, so "changed straight away" would not always be true.
     */
    dispatcher.register_command("settings/smooth-players", Thread::Background,
        [apply_to_open_game](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(false);
            if (!write_launcher_config({ { "smooth_players", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            apply_to_open_game();
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("message", enabled
                ? "Other players will be drawn smoother from the next launch."
                : "Other players will be drawn as standard from the next launch.");
            responder.ok(std::move(result));
        });

    /**
     * Which in-game buy menu the player gets (4 Oct 2026): the new grid, or
     * the original wheel. Stored in the controller config and handed to the
     * game at launch as the cs_buygrid cvar. From 12 Oct 2026 it is also
     * handed to a game that is already open, which swaps menus straight away
     * (the buy menu script reads cs_buygrid every time it updates).
     */
    dispatcher.register_command("settings/buy-grid", Thread::Background,
        [apply_to_open_game, applied_message](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(true);
            if (!write_launcher_config({ { "buy_grid", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            const GameSettingsApplied applied = apply_to_open_game();
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("applied", settings_applied_name(applied));
            result.set("message", applied_message(applied, enabled
                ? "The new buy menu will show in game from the next launch."
                : "The original buy menu will show in game from the next launch."));
            responder.ok(std::move(result));
        });

    /**
     * Whether the mouse is kept on the game's screen while the game is the
     * active window (26 Sep 2026). Read by the running game's mouse lock every
     * couple of seconds, so it takes effect straight away.
     */
    dispatcher.register_command("settings/lock-cursor", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(true);
            if (!write_launcher_config({ { "lock_cursor", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("message", enabled
                ? "The mouse will stay on the game's screen while you are playing."
                : "The mouse can now move onto other screens while you are playing.");
            responder.ok(std::move(result));
        });

    /**
     * The in-game watermark (28 Sep 2026): whether it shows at all, and
     * whether it shows in the menus too or only during matches. Handed to the
     * game at launch as cvars (kWatermarkCvar), so a change applies from the
     * next game.
     */
    dispatcher.register_command("settings/watermark", Thread::Background,
        [apply_to_open_game, applied_message](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(true);
            if (!write_launcher_config({ { "watermark", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            const GameSettingsApplied applied = apply_to_open_game();
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("applied", settings_applied_name(applied));
            result.set("message", applied_message(applied, enabled
                ? "The watermark will show in game from the next launch."
                : "The watermark will be hidden in game from the next launch."));
            responder.ok(std::move(result));
        });

    /**
     * Local match recordings (4 Oct 2026): whether the game saves a
     * recording of every match on this PC. Handed to the game at launch
     * (cs_autorecord), so a change applies from the next game.
     */
    dispatcher.register_command("settings/record-matches", Thread::Background,
        [apply_to_open_game, applied_message](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(true);
            if (!write_launcher_config({ { "record_matches", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            const GameSettingsApplied applied = apply_to_open_game();
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("applied", settings_applied_name(applied));
            result.set("message", applied_message(applied, enabled
                ? "Matches will be recorded from the next time the game starts."
                : "Matches will not be recorded from the next time the game starts."));
            responder.ok(std::move(result));
        });

    /**
     * Keep running in the system tray when closed (14 Nov 2026). On unless
     * turned off. Closing the launcher then hides it in the notification area
     * (the hidden icons arrow at the bottom right of the taskbar) instead of
     * shutting it down, so the player stays online. The tray icon opens it
     * again; right-clicking it has Quit. Takes effect straight away.
     *
     * Thread::Caller: the tray icon belongs to the window's thread.
     */
    /**
     * Faster into matches (18 Nov 2026): when a match is found the launcher
     * opens the game at its menu, and the moment the server is ready it joins
     * by itself, the same as pressing CONNECT. On unless turned off. Read by
     * the matchmaking poll thread (web_view_host_matchmaking_poll.cpp) on every match.
     */
    // The "come and play" card (18 Nov 2026): on unless turned off. Read by
    // the matchmaking poll thread (idle_nudge_enabled). Turning it off also
    // takes down a card that is up.
    dispatcher.register_command("settings/idle-nudge", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(true);
            if (!write_launcher_config({ { "idle_nudge", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            if (!enabled) {
                idle_nudge_clear();
            }
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("message", enabled
                ? "You will be told when players are searching and you have not played for a while."
                : "You will not be told when players are searching.");
            responder.ok(std::move(result));
        });

    dispatcher.register_command("settings/fast-join", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(true);
            if (!write_launcher_config({ { "fast_join", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("message", enabled
                ? "The game will open when a match is found and join as soon as the server is ready."
                : "You will press Connect yourself when the server is ready.");
            responder.ok(std::move(result));
        });

    dispatcher.register_command("settings/close-to-tray", Thread::Caller,
        [&window](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(true);
            if (!write_launcher_config({ { "close_to_tray", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            window.close_to_tray_changed(enabled);
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("message", enabled
                ? "The launcher will keep running in the system tray when you close it."
                : "The launcher will shut down fully when you close it.");
            responder.ok(std::move(result));
        });

    dispatcher.register_command("settings/watermark-always", Thread::Background,
        [apply_to_open_game, applied_message](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(true);
            if (!write_launcher_config({ { "watermark_always", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            const GameSettingsApplied applied = apply_to_open_game();
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("applied", settings_applied_name(applied));
            result.set("message", applied_message(applied, enabled
                ? "The watermark will show in the menus and in matches from the next launch."
                : "The watermark will only show during matches from the next launch."));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("settings/steam-bridge", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const bool enabled = params["enabled"].as_bool(false);
            if (!write_launcher_config({ { "steam_bridge_enabled", enabled ? "1" : "0" } })) {
                responder.fail("The settings file could not be written.");
                return;
            }
            json::Value result = json::Value::object();
            result.set("enabled", enabled);
            result.set("message", enabled ? "Steam session bridge enabled."
                                          : "Steam session bridge disabled.");
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
