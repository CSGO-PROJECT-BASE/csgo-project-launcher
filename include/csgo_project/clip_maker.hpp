#pragma once

// Highlight clips (4 Oct 2026): a video of the player's best moment of a
// match, made entirely on the player's own PC, out of sight.
//
// Nothing here touches the host. The pieces:
//
//   1. The game already saves a recording of every match on this PC
//      (csgo\cs_recordings, see GameLaunchSettings::recordMatches). It is
//      from the player's own eyes, which is what a clip should look like.
//   2. assets\tools\cs-clip.exe (the match analysis reader, built for
//      Windows) reads that recording and says where the player's best
//      highlight is, in the recording's own ticks.
//   3. A small script file the game reads beside the recording (<name>.vdm)
//      tells it to jump to that moment and film it (startmovie: a picture per
//      frame plus the sound). When the kills are far apart it films each
//      fight as its own piece and jumps over the wait between them.
//   4. The launcher starts the game on the recording IN THE BACKGROUND: its
//      window is kept off the screen and out of the taskbar, its sound is
//      silenced in Windows, and the mouse and keyboard are never taken. The
//      player carries on with whatever they were doing. When the filming is
//      done the launcher closes the game itself.
//   5. ffmpeg (assets\tools\ffmpeg.exe) joins the pictures and sound into one
//      .mp4 with a moving title card at the start (what kind of clip it is,
//      the player's name, the map and round), wiped away by a blue panel
//      (assets\clip\intro_wipe.png, with intro_whoosh.wav under it), and the
//      CS:GO Project sweep at the end (outro_curtain.png, outro_logo.png).
//
// THE PLAYER'S OWN SETTINGS ARE NEVER CHANGED. Filming wants its own picture
// settings (1920 by 1080, high detail, no net graph), so the game is started
// with a settings folder of its own (csgo\cs_clips\_settings, handed over as
// USRLOCALCSGO). The player's crosshair and view model are copied into it so
// the clip looks like their game. As a second line of defence the player's
// real settings files are remembered before the start and put back afterwards
// if anything changed them.
//
// The clip ends up in csgo\cs_clips. One clip is made at a time.
//
// NAMES (7 Oct 2026). A clip used to be named after its recording
// ("2026-10-04_21-05_de_mirage_round12.mp4"). It is now named for what it
// shows: "Mirage 4k.mp4", "Inferno Ace.mp4", "Dust 2 1v3 Clutch.mp4", with
// " (2)" and so on when that name is taken. Which match and round each clip
// is of is kept in a small list beside them (cs_clips\_settings\
// clip_names.txt), which is how a match page still finds its clip. Clips made
// before this are given the new kind of name the first time the Clips page is
// opened.

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace cs {

class GameProcess;
class ClientState;
struct GameLaunchSettings;

namespace clips {

struct Status {
    // idle, working (finding the highlight), filming (the game is running
    // out of sight), encoding (making the video), done, failed
    std::string state = "idle";
    std::string message;
    // The finished video, or the folder of pictures when there is no encoder.
    std::string file;
    // How far along, 0 to 100, while filming or encoding.
    int percent = 0;
};

// What a clip is made from.
struct Request {
    std::string map;
    // When the map ended (unix seconds), for finding the recording.
    long long endedAt = 0;
    unsigned long long steamId = 0;
    // The title card as a PNG picture (the bytes themselves): three pictures
    // of 1920 by 1080 stacked in one, with a see-through background. Drawn by
    // the launcher's page (ui/src/clipCard.ts). Empty for a clip with no
    // title card.
    std::string introCardPng;
    // Asks the host for the starting values the game server's own recordings
    // have (11 Oct 2026, see fill_missing_baselines): for each of up to three
    // of the player's matches on this map nearest the time, class number ->
    // its details. Only called when the player's recording is missing some.
    // Empty when there are none, or no way to ask.
    std::function<std::vector<std::map<std::string, std::string>>()> serverBaselines;
    // THE DEMOS PAGE (10 Nov 2026): make the clip from this one recording
    // instead of finding the match's recordings by map and time. Must be a
    // .dem inside the game's csgo folder (demos::demo_path checks that).
    std::filesystem::path recording;
    // The player's launcher username. The reader looks for the player by
    // Steam id first and by this name when the recording has nobody with
    // that id (a recording someone else made, say). Empty to look by id only.
    std::string playerName;
    // 19 Nov 2026: called once, on the clip's own thread, when the clip is
    // made (status "done"). Not called when it fails. Used to count the clip
    // against a free player's daily allowance only once it exists.
    std::function<void()> onDone;
};

// The player's best highlight of the match, as the reader names it and as the
// title card shows it.
struct Found {
    bool ok = false;
    // Why not, when ok is false.
    std::string error;
    long long round = 0;
    long long kills = 0;
    // For a clutch: how many enemies the player was alone against.
    long long versus = 0;
    // ace, multiKill or clutch.
    std::string kind;
    // The headline ("HEADSHOT FRENZY", "4K", "1v3 CLUTCH") and up to three
    // short extras ("3 headshots", "AK-47"). Empty from a reader older than
    // these names; the page then works the headline out from the kind.
    std::string title;
    std::vector<std::string> tags;
};

// Reads the player's own recording of the match and says what their best
// highlight is. Takes a few seconds on a long match. The answer is kept, so
// start() straight afterwards does not read the recording again.
Found find(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir, const Request& request);

// One piece of a highlight to film, in the recording's own ticks. A highlight
// is every kill the player made in the round; kills far apart are filmed as
// separate pieces and the wait between them is left out (6 Oct 2026).
struct Piece {
    long long fromTick = 0;
    long long toTick = 0;
};

// The recordings of the match that ended at `endedAt` (unix seconds) on
// `map`, newest first. The newest file in csgo\cs_recordings for that map
// which was started in the three hours before the match ended is the match;
// an older one is part of it too when it stopped no more than five minutes
// before the next one started (the player rejoined, or the game started the
// recording again). Empty when there is none. `map` may be a workshop path;
// only its last part counts.
std::vector<std::filesystem::path> find_recordings(const std::filesystem::path& gameRoot, const std::string& map,
                                                   long long endedAt);

// The newest of those, or empty.
std::filesystem::path find_recording(const std::filesystem::path& gameRoot, const std::string& map,
                                     long long endedAt);

// What piece number `index` of `count` is filmed as inside the clip's folder:
// "frame" when there is only one piece, otherwise "p1_", "p2_" and so on. The
// game adds the picture number and ".jpg", and ".wav" for the sound.
std::string piece_prefix(std::size_t index, std::size_t count);

// The script the game reads beside a recording: jump to just before each
// piece, film it into csgo\<movieFolder>\<piece_prefix>, stop, and jump on
// to the next. It does not close the game; the launcher does that.
std::string vdm_text(const std::vector<Piece>& pieces, const std::string& movieFolder, int framesPerSecond);
// The same with the pictures saved as "jpg" (squashed by the game as it
// films) or "tga" (saved as they are: much quicker for the game, five times
// the space). See film_picture_ending.
std::string vdm_text(const std::vector<Piece>& pieces, const std::string& movieFolder, int framesPerSecond,
                     const std::string& pictureEnding);

// The same for one stretch filmed under a name of the caller's choosing.
std::string vdm_text(long long fromTick, long long toTick, const std::string& moviePath, int framesPerSecond);

// THE FILMING GAME'S CONSOLE (10 and 11 Oct 2026): the filming game is started
// with "+playdemo" on its start-up line. On a slower PC that line runs before
// the game is ready, and it writes "Deferring playdemo command!". Our game
// build then plays it by itself once its main menu has loaded ("Executing
// deferred playdemo: ..."), which can take a minute or two (a player's console
// log of 11 Oct 2026). The 2017 engine code dropped the command instead, and
// the first version of this (10 Oct) was written from that, so it asked again
// every five seconds; an ask that lands while the recording is already loading
// starts it loading again.
//
// So while it waits for the first picture the launcher reads the filming
// game's console (it is started with -condebug). Only when the game put the
// recording aside AND has not started it by itself a minute later is it told
// "playdemo" again through its window. This is what the console says:
struct PlaybackNews {
    bool playing = false;      // "Playing demo from ..." (or "Demo ... is incomplete")
    bool putAside = false;     // "Deferring playdemo command!"
    bool runsItself = false;   // "Executing deferred playdemo: ..."
};
PlaybackNews playback_news(const std::string& consoleText);

// Whether `name` is safe to put after "playdemo " in the game's console: no
// command separators, quotes or line breaks, and not empty.
bool plain_play_name(const std::string& name);

// RECORDINGS THE GAME SAVED INCOMPLETE (11 Oct 2026). A recording that the game
// started part way through a match (the HUD's "record", or the launcher's
// "stop" followed by the HUD's next "record") has its saved list of the game's
// tables written with the names but none of the details. Every recording of
// the owner's from 9 and 10 October is like this, and so was a player's
// Overpass. The list of starting values for each kind of object
// ("instancebaseline") is then incomplete: the values made between the player
// joining the server and the recording starting are in neither the list nor
// anywhere else in the file. The filming game stops with "GetDynamicBaseline:
// FindStringIndex(1-CAK47) failed." the first time it meets one of them (an
// AK, here). Leaving the saved list out (8 Oct 2026) cannot bring them back.
//
// Reads the start of `recording` and returns how many starting values its
// saved list names that the file has no details for anywhere before it (0
// when the list has its details, or nothing is missing), filling `missing`
// with their class numbers. -1 when the file cannot be read this way.
//
// 26 Oct 2026: `savedListBlank`, when given, is set to whether the saved list
// has no details at all. Such a recording has also lost the names of every
// player who joined while the player was connecting (in matchmaking, nearly
// everyone), even when no starting value is missing; see fill_missing_baselines.
int missing_baselines(const std::filesystem::path& recording, std::vector<std::string>* missing,
                      bool* savedListBlank = nullptr);

// THE SAFETY NET FOR RECORDINGS SAVED INCOMPLETE (11 Oct 2026). The game
// server records every match too (GOTV), and its recording has every starting
// value the server made. The server's recording reader (cs-demo-stats) sends
// them to the host with the match's figures, and the launcher asks for them
// when a player's recording is missing some (Request::serverBaselines).
//
// Writes `out`: a copy of `recording` whose saved list of starting values has
// all its details, from the player's own recording where it has them and from
// `serverBaselines` where it does not. Refused (false, with `why`) unless every
// starting value the player's recording does have is in `serverBaselines` byte
// for byte: values are made fresh at every map load, so this proves the two
// recordings are of the same match. On success `why` says what was done.
//
// Proved by hand first: the player's Mirage of 11 Oct 2026 was missing class
// 42 (CCSRagdoll); the server's recording of that match had all 32 of the
// player's values byte for byte, plus 42, and the filled-in copy filmed.
//
// THE PLAYER LIST TOO (26 Oct 2026). A player's Cache recording had its saved
// list blank and only two names in it (GOTV and the player): the other nine
// joined while he was connecting, and their names were only in the blank list.
// Their kills and deaths had no names, so his Deagle ace read as a 2k and no
// clip could be made. `serverBaselines` may now also hold the server
// recording's player list entries, named "u" and the slot number ("u3"). Any
// slot the player's recording has no entry for is filled from them, after the
// same-match check: each player the recording does name must have the same
// user id and Steam id in the server's entry for that slot. Returns false with
// `why` "nothing to fill in" when no value is missing and no name is either.
bool fill_missing_baselines(const std::filesystem::path& recording,
                            const std::map<std::string, std::string>& serverBaselines,
                            const std::filesystem::path& out, std::string& why);

// The map a recording's name ends in, without the "_2", "_3" the game adds to
// the next file when a recording carries on into a new connection.
std::string recording_base_map(const std::string& recordedMap);

// WHY SOME RECORDINGS CLOSED THE FILMING GAME (7 Oct 2026): a recording keeps
// the commands the player's own game ran during the match, and the game runs
// them again when the recording is played. A player who changed the screen
// size in the settings menu mid-match left "mat_setvideomode 1440 1080 0 0"
// in the recording, and the filming game stopped with a fatal error (exit
// code 100) the moment it reached it. So a recording holding such commands
// is filmed from a cleaned copy.
//
// Whether a command saved inside a recording is one the filming game must
// not run again: anything that changes the screen, saves settings, loads
// something else, or ends, records or films. Keys and menus are harmless.
bool risky_saved_command(const std::string& command);

// Looks through `recording` for such commands. When there are any, writes a
// copy at `cleaned` in which each is blanked out with spaces (so nothing
// else in the file moves) and returns how many; the recording itself is
// never changed. Returns 0, and writes nothing, when there are none. Returns
// -1 when the recording could not be read through or the copy not written.
// `blanked`, when given, receives the commands that were blanked.
//
// A SECOND CAUSE, AND THE ONE BEHIND THE DUST 2 AND VERTIGO RECORDINGS
// (8 Oct 2026): a recording starts with what the game was sent when it
// joined, and then a saved list of the game's tables (models, sounds,
// players and so on) as they stood when the recording began. In some
// recordings that list was saved with every detail missing. Played back,
// the game loads the empty list over the good tables and stops with a fatal
// error (exit code 100) a second later. Such a list has its count of tables
// set to nought in the cleaned copy, so the game keeps the good tables. It
// counts as one in the number returned, and `tablesSkipped`, when given, is
// set to whether that was done. Why the game sometimes saves the list empty
// is not known yet.
//
// A THIRD CAUSE: THE TEAM MENU OVER THE WHOLE CLIP (12 Oct 2026). Since 11
// Oct a recording starts the moment the player joins (see
// GameProcess::set_match_recording), so it holds the server telling the
// game to open the team menu. In the match the player's own game closes that
// menu when they are put on a team, but that closing is not in the
// recording. Played back, the menu opens and nothing ever closes it, so some
// clips showed nothing but the team menu. In the copy, each such message
// (the team menu, and the welcome message that can come before it) has its
// "open" byte set to nought, so it closes the menu instead. Each counts as
// one in the number returned, and `menusClosed`, when given, receives how
// many there were. The game's own script also keeps the team menu hidden
// while a clip is filmed (cs_watermark.js), in case it is opened some other
// way.
int clean_recording(const std::filesystem::path& recording, const std::filesystem::path& cleaned,
                    std::vector<std::string>* blanked = nullptr, bool* tablesSkipped = nullptr,
                    int* menusClosed = nullptr);

// What ffmpeg is asked to do to join the sound of several pieces into one
// file, run from inside the folder of pictures. Each piece is its sound file
// (empty when the game saved none: silence is used) and how many pictures it
// has; its sound is made exactly that long.
std::vector<std::string> join_sound_arguments(const std::vector<std::pair<std::string, int>>& pieces,
                                              int framesPerSecond, const std::string& output);

// WHY THE SOUND OF SOME CLIPS CAME LATE (7 Oct 2026): on some PCs the game's
// sound mixer is behind when filming starts, most of all after a long jump
// through the recording. The sound file the game saves then starts with a
// second or two of near silence that has no pictures, and every shot after
// it is heard that much late. The file is longer than its pictures by
// exactly that much, so the extra is taken off the START and the end of the
// sound meets the end of the pictures.
//
// The same instructions, with `leads[i]` seconds taken off the start of
// piece i's sound first (missing or zero entries take nothing off).
std::vector<std::string> join_sound_arguments(const std::vector<std::pair<std::string, int>>& pieces,
                                              const std::vector<double>& leads, int framesPerSecond,
                                              const std::string& output);

// How long a sound file the game saved runs, in seconds. 0 when it is not a
// sound file this code can read.
double wav_seconds(const std::filesystem::path& file);

// How much to take off the start of a piece's sound: how much longer the
// sound is than its `frames` pictures. 0 when it is not longer, when the
// difference is under two pictures, or when it is too large to be believed.
double sound_lead_seconds(double soundSeconds, int frames, int framesPerSecond);

// The commands the game runs before filming (csgo\cfg\csgo_project_clip.cfg).
std::string film_cfg_text();

// The picture settings filming uses, made from the player's own video.txt so
// the graphics card details in it stay right. Empty when `playersOwn` is not
// a settings file.
std::string film_video_txt(const std::string& playersOwn);

// The same picture settings at another size (28 Nov 2026, the montage maker).
std::string film_video_txt(const std::string& playersOwn, int width, int height);

// What ffmpeg is asked to do, run from inside the folder of pictures.
// `frames` pictures at `framesPerSecond`; `sound` when frame.wav is there;
// The title card needs `introCard` (the tall picture from the launcher's
// page) and `introWipe` (the blue panel); `introWhoosh` is the sound that
// goes with the panel. The ending needs both outro pictures. Each is a file
// name or path, empty to leave that part out.
std::vector<std::string> encoder_arguments(int frames, int framesPerSecond, bool sound,
                                           const std::string& introCard, const std::string& introWipe,
                                           const std::string& introWhoosh, const std::string& outroCurtain,
                                           const std::string& outroLogo, const std::string& output,
                                           const std::string& pictureEnding = "jpg", double endHold = 0.0);
// `endHold` (25 Dec 2026): seconds the last picture is held before the ending,
// when the clip was cut short to end before the end-of-match film
// (clip_end_before_film.hpp).

// THE KIND OF PICTURE THE GAME SAVES WHILE IT FILMS (28 Nov 2026, evening).
// "jpg" (as it always was) or "tga". A clip filmed on 27 Oct 2026 on the
// owner's PC shows the game saving 16.6 pictures a second, and most of that
// time is the game squashing each picture into a JPEG on its main thread. A
// TGA is the picture as it is: nothing to squash, but about six megabytes at
// 1920 by 1080 instead of one. So TGA is used only where that is the better
// deal: on a solid-state drive (a spinning disk would be held up writing
// them) with room for them all; JPEG everywhere else.
//   `folder` is where the pictures go; `tgaBytes` is the most space the run
//   needs with TGA pictures. `why` says which was picked and why, for the log.
std::string film_picture_ending(const std::filesystem::path& folder, double tgaBytes, std::string& why);
// True for a picture the game films (.jpg or .tga).
bool filmed_picture(const std::filesystem::path& path);
// The size of one TGA picture the game saves at this size: 24 bits a dot.
double tga_picture_bytes(int width, int height);

// Starts making the clip and returns straight away; status() says how it is
// going. `launcherDir` is where the launcher's own files are (for
// assets\tools and assets\clip). Returns false, with the reason in status(),
// when it could not even start.
bool start(GameProcess& game, ClientState& state, const GameLaunchSettings& settings,
           const std::filesystem::path& launcherDir, const Request& request);

Status status();

// The finished video of this match's highlight, when one has been made on
// this PC: the newest csgo\cs_clips\<recording>_round<N>.mp4. Empty when
// there is none (5 Oct 2026).
std::filesystem::path existing(const GameLaunchSettings& settings, const Request& request);

// Opens a finished clip in the player's usual video player. Only a .mp4
// inside the game's own cs_clips folder is opened.
bool open_video(const std::filesystem::path& video);

// "de_mirage" -> "Mirage", "de_dust2" -> "Dust 2", "workshop/123/de_cache" ->
// "Cache". Only letters, digits and spaces, so it is safe in a file name.
std::string pretty_map_name(const std::string& map);

// What a highlight is called in a clip's name: the reader's own headline
// ("One Tap Clutch", "4k Clutch", "Hat Trick"), or from an older reader
// "Ace", "4k", "1v3 Clutch", or "Highlight" when the reader did not say.
std::string clip_label(const Found& found);

// The clip's name without ".mp4": "Mirage 4k".
std::string clip_title(const std::string& map, const Found& found);

// One finished clip on this PC, for the Clips page.
struct ClipFile {
    // The file's name inside csgo\cs_clips ("Mirage 4k.mp4").
    std::string file;
    // The same without ".mp4".
    std::string title;
    // The map it was played on ("de_mirage") and the round, when known.
    std::string map;
    long long round = 0;
    // When the match was started and when the clip was made (unix seconds;
    // 0 when not known).
    long long playedAt = 0;
    long long madeAt = 0;
    long long bytes = 0;
};

// The game's cs_clips folder, or empty when the game's place is not set.
std::filesystem::path clips_folder(const GameLaunchSettings& settings);

// The Steam profile settings folder beside video.txt for this account and
// game, or empty when there is none (never the game's own csgo\cfg).
std::filesystem::path steam_profile_cfg_folder(const std::filesystem::path& gameRoot, unsigned long long steamId);

// The account signed in to Steam right now (ActiveUser), 0 when none.
unsigned long long active_steam_account();

// Every finished clip on this PC, newest first. It only reads the folder,
// so it answers at once. A clip still carrying an old kind of name is listed
// as "Mirage round 12" until rename_old_clips_soon gets to it.
std::vector<ClipFile> list(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                           unsigned long long steamId);

// Gives clips with an old kind of name the new kind, behind the page: each
// one's recording is read to find out what it shows, a few seconds per clip,
// once. True while that is going on (the page then asks for the list again).
bool rename_old_clips_soon(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                           unsigned long long steamId);
// The same, done before it returns. For the tests.
void rename_old_clips_now(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                          unsigned long long steamId);

// The full path of a clip named by the Clips page, or empty unless it is the
// plain name of a .mp4 that is really inside cs_clips.
std::filesystem::path clip_path(const GameLaunchSettings& settings, const std::string& file);

// Opens Windows' file window with that clip picked out.
bool show_in_folder(const std::filesystem::path& video);

// Deletes a clip and forgets its name.
bool remove_clip(const GameLaunchSettings& settings, const std::string& file);

// Whether a clip is being filmed or made right now.
bool busy();

// Called when the launcher is closing (11 Oct 2026): the filming game, which
// is out of sight, is closed with its sound turned back on, and no second try
// is started. Before, the launcher refused to close while the hidden game ran
// ("Counter-Strike is still running"), and a second try was started as it
// closed, which crashed it. Returns at once; busy() turns false once done.
void stop_filming();

// The first line in `consoleText` that the game writes just before it stops
// on an error box ("GetDynamicBaseline: FindStringIndex(42-CCSRagdoll)
// failed.", "Host_Error: ..."), or empty. The filming game is closed as soon as
// one is seen (11 Oct 2026).
std::string fatal_console_line(const std::string& consoleText);

// Called when a NORMAL game has been started. Windows remembers a silenced
// program, so if a filming game was ever closed before its sound could be
// turned back on (a crash, the PC switched off), this turns it back on for
// the game that has just started. Does nothing otherwise.
void game_started(unsigned long processId, const std::filesystem::path& gameRoot);

// ---------------------------------------------------------------------------
// THE MONTAGE MAKER (28 Nov 2026)
//
// Raw footage for frag movies, the job HLAE did for CS:GO. It is a separate
// thing from the highlight clip above: a highlight clip is one finished video
// of one best moment, with a title card and the CS:GO Project ending. The
// montage maker films the kills the player PICKS, each as its own file, clean
// (no title card, no ending, no HUD, only the player's own kills in the kill
// feed), at a high frame rate (400 a second unless changed) and a wide field
// of view (110 unless changed), for an editor to cut together.
//
// It uses the same filming as the highlight clip: the game plays the player's
// own recording out of sight and saves a picture per frame with the sound.
// What is different:
//
//   - The player's kills come from the reader's "montage" command, which lists
//     every kill in the recording and every stretch the player had a scope up.
//   - The wide field of view is the game's own fov_cs_debug. That command also
//     overrides a scope's zoom, so the script switches it off for exactly the
//     stretches the player was scoped and back on afterwards.
//   - The HUD is taken away with the game's own cl_draw_only_deathnotices, and
//     the game's CS:GO Project script (cs_watermark.js) hides every kill
//     feed line that is not the player's own (setinfo cs_montage_feed).
//   - Each stretch of footage is made into its own video WHILE the next one is
//     being filmed, and its pictures deleted, so a long session does not need
//     tens of gigabytes of free space.
//   - Footage goes to csgo\cs_montage, not cs_clips, so it never shows on the
//     Clips page or gets uploaded as a clip.
//
// One thing is filmed at a time, clip or montage: busy() covers both.

struct MontageOptions {
    // Pictures a second of the footage. 400 is the frag movie standard: an
    // editor blends them down for motion blur, or slows them for slow motion.
    int framesPerSecond = 400;
    // The field of view. 0 leaves the game's own (90).
    int fieldOfView = 110;
    // What is on screen: 0 nothing at all, 1 only the kill feed, 2 the whole HUD.
    int hud = 1;
    // The kill feed shows every kill, not only the player's own.
    bool everyKill = false;
    bool crosshair = true;
    // The CS:GO Project watermark. Off unless the player switches it on.
    bool watermark = false;
    // How much is filmed before each kill and after it, in seconds.
    double secondsBefore = 4.0;
    double secondsAfter = 2.0;
    // 0 high (the default), 1 the highest (much bigger files).
    int quality = 0;

    // ---- Added later on 28 Nov 2026 (the rest of what HLAE does) ----

    // The gun in the player's hands. On unless switched off.
    bool showGun = true;
    // Players' voice chat in the footage's sound (12 Dec 2026). Off unless
    // switched on: the filming game normally has voice_enable 0.
    bool voiceChat = false;
    // What each stretch is saved as: 0 an .mp4 (H.264), 1 a .mov (ProRes 422
    // HQ, the editing format), 2 the pictures themselves in a folder with the
    // sound beside them.
    int format = 0;
    // Motion blur blended in for the player: 0 off, otherwise the pictures a
    // second of the FINISHED video (30 or 60). The footage is still filmed at
    // framesPerSecond; every so many filmed pictures are blended into one.
    int blur = 0;
    // The picture's height: 720, 1080, 1440 or 2160 (always 16:9).
    int height = 1080;
    // Extra layers. Each is the same footage filmed again as files of its
    // own: how far away everything is (for blur and fog in editing), and the
    // scene with the other players left out.
    bool layerDepth = false;
    bool layerNoPlayers = false;
    // WHOSE EYES, OR WHICH CAMERA. "eyes" is the player's own view, and the
    // only one a player's own recording can give. The rest need the game
    // server's recording of the match: "victim" (through the victim's eyes),
    // "third" (behind the player), and the camera shots "orbit", "flyin",
    // "topdown", "side", "reverse" and "custom" (the player's own points).
    std::string view = "eyes";
    // The camera shots' settings: how far out (1 is the usual distance), how
    // much higher (game units), how many degrees an orbit travels, and which
    // side (1 the player's right, -1 their left).
    double cameraDistance = 1.0;
    double cameraHeight = 0.0;
    double cameraSweep = 140.0;
    int cameraSide = 1;

    // ---- Added in the evening of 28 Nov 2026 ----

    // Camera shots only: the camera's movement is saved beside each video as
    // a script for After Effects and a script for Blender, so an editor can
    // put 3D text and objects into the scene (what HLAE's camera export is
    // for).
    bool cameraFiles = false;
    // Two more layers, each a video of its own: the other players on a plain
    // green background, and the gun in the player's hands on green. Each is
    // worked out from two matching passes, one with the thing and one
    // without it (see "MATTES" in clip_maker_montage.inc).
    bool layerGreen = false;
    bool layerGun = false;
    // PLAYERS THROUGH WALLS (17 Dec 2026): one more layer, a video of its
    // own with the screen black and every other player flat white, the map
    // left out, so a player behind a wall still shows (GC movie layer
    // "xray"). For the frag movie's X-ray on a wallbang.
    bool layerXray = false;

    // ---- Added on 29 Nov 2026 ----

    // With layers: the filming game stays open between them and is told to
    // play the recording again, instead of being closed and started again
    // for each one. Saves the game's start-up time for every layer. If the
    // game does not start playing again, it is closed and started fresh as
    // before, so this can only ever save time. Off films every layer in a
    // fresh game, the way it was first built.
    bool sameGame = true;

    // ---- Added on 2 Dec 2026 (asked for by a player) ----

    // How the kills are put into videos: 0 one video per kill (kills a second
    // apart or less share one, as before), 1 one video per round (every kill
    // picked from the same round filmed as one stretch, gaps included, like a
    // highlight clip), 2 a full montage (each kill's video as with 0, then
    // all of them joined end to end into one more video; the single videos
    // are kept too).
    //
    // 12 Dec 2026: 3 "MAKE AND EDIT VIDEO". The picked kills are filmed, with
    // the depth and green screen layers, and then cut into one finished frag
    // movie (see "THE FRAG MOVIE" below). Only through a film list
    // (montage_queue_start); anywhere else it films as 0.
    int output = 0;

    // ---- Added on 12 Dec 2026: how the frag movie (output 3) is edited ----

    // The look: 0 clean, 1 cinematic, 2 hard hitting.
    int movieLook = 0;
    // The beats a minute the kills are cut to, for the player's own music
    // (0: no beat; otherwise 80 to 200).
    int movieTempo = 0;
    // Depth effects (the far background softened), from the depth layer.
    bool movieDepth = true;
    // Player effects (the players kept sharp, and the map losing its colour
    // at a kill), from the green screen layer.
    bool moviePlayers = true;
    // Speed changes: dead time played faster, big kills played slowly.
    bool movieSpeed = true;
    // 0 a strong clip first and the best saved for last, 1 as they happened.
    int movieOrder = 0;
    // Words shown at the very start (empty for no title).
    std::string movieTitle;
    // The CS:GO Project logo at the very end, and its line under the title.
    bool movieEnding = true;

    // ---- Added on the evening of 12 Dec 2026: the player's own music ----

    // The song the movie is cut to: a file name inside the game's
    // csgo\cs_montage\_music folder (montage/pick-music copies the song the
    // player picks there). Empty for none: the game's sound only.
    std::string movieMusic;
    // From a server recording, each multi-kill ends on a short cut to the
    // victim's own eyes as they are shot. This films every kill a second
    // time through the victim's eyes.
    bool movieVictims = true;
    // Set by the launcher only, never by the page: this run of a movie's
    // film list films the victims' views (no layers, a second each).
    bool movieVictimRun = false;

    // ---- Added on 17 Dec 2026 ----

    // X-ray on wallbangs: on a kill through a wall the world's outlines are
    // drawn in neon and held (from the depth layer), and the players-through-
    // walls layer (layerXray, filmed as well) outlines the enemy behind the
    // wall too. Off unless the player picks it.
    bool movieXray = false;
    // CHAMS (18 Dec 2026): the colours the players are drawn in through the
    // walls, the enemy team's and the player's own team's, as #RRGGBB. Both
    // white unless the player picks others. Used when the movie is edited,
    // so a change needs no filming again.
    std::string movieXrayEnemy = "#FFFFFF";
    std::string movieXrayTeam = "#FFFFFF";
    // 18 Dec 2026 (the owner's call): the edit picks the colours itself, the
    // ones that stand out most from what is behind the players in that clip
    // (movie_chams_auto). On unless the player turns it off to pick their own.
    bool movieXrayAuto = true;
};

// One point of a camera path: where the camera is and which way it looks,
// as the game's own spec_pos command prints them.
struct MontageCameraPoint {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double pitch = 0.0;
    double yaw = 0.0;
    // 28 Nov 2026, evening. A point of the player's own path can also say:
    // TILT, in degrees (the camera leaning to its right is positive);
    // ZOOM, as a field of view in degrees (0 leaves the camera's own, 90;
    // smaller zooms in); and WHEN the camera should be there, in seconds
    // from the path's first point (below 0 when not said: the points are
    // then spread evenly). The game's own camera commands can do none of the
    // three, so the tilt and the zoom are done to the pictures afterwards,
    // which for a camera turning about its own line of sight, or narrowing
    // its view, comes to exactly the same picture.
    double roll = 0.0;
    double fov = 0.0;
    double time = -1.0;
};

// The same options with every value brought inside what the filming can do.
MontageOptions montage_checked(const MontageOptions& options);

// One of the player's kills in a recording, for the Montage page.
// A gunshot or a reload the player made (17 Dec 2026, the frag movie's
// sound sync): the recording's tick, what it was and the gun.
enum MontageSoundKind {
    kMontageSoundShot = 0,     // the gun went off
    kMontageSoundReload = 1,   // a reload started (server recordings leave most out)
    kMontageSoundReloaded = 2, // the magazine filled up again: the reload just finished
};
struct MontageSound {
    long long tick = 0;
    int kind = kMontageSoundShot;
    std::string weapon;
};

struct MontageKill {
    long long tick = 0;
    long long round = 0;
    // Which of the player's kills that round this was (1 is the first) and
    // how many they made in it.
    long long number = 0;
    long long of = 0;
    // The round was a clutch the player won, alone against this many.
    long long versus = 0;
    // Seconds since the round went live.
    double time = 0.0;
    std::string victim;
    std::string weapon;
    std::string place;
    bool headshot = false;
    bool wallbang = false;
    bool smoke = false;
    bool noscope = false;
    bool blind = false;
    bool air = false;
    // Where the player and the victim stood, and the victim's Steam id (0 for
    // a bot), for the camera views.
    double killerAt[3] = {0.0, 0.0, 0.0};
    double victimAt[3] = {0.0, 0.0, 0.0};
    unsigned long long victimId = 0;
};

// What the reader found in one recording.
struct MontageRecording {
    bool ok = false;
    // Why not, when ok is false.
    std::string error;
    std::string map;
    std::string player;
    double tickRate = 64.0;
    long long rounds = 0;
    std::vector<MontageKill> kills;
    // When the player had a scope up: from tick, to tick.
    std::vector<std::pair<long long, long long>> scopes;
    // Every change of the player's field of view: tick, degrees (90 with no
    // scope up). Empty from a reader that does not give it.
    std::vector<std::pair<long long, int>> fovs;
    // The player's own Steam id as the recording has it.
    unsigned long long steamId = 0;
    // Every gunshot and reload of the player, in order (17 Dec 2026). Empty
    // from a reader older than that.
    std::vector<MontageSound> sounds;
    // Where the end-of-match film starts, 0 for none or an older reader
    // (25 Dec 2026, clip_end_before_film.hpp).
    long long filmTick = 0;
    // Where the picture first changes after it, 0 if unknown (montage_hold_after_film.hpp).
    long long filmMoveTick = 0;
};

// What montage footage is made from.
struct MontageRequest {
    // The recording: a .dem inside the game's csgo folder (demos::demo_path).
    std::filesystem::path recording;
    unsigned long long steamId = 0;
    std::string playerName;
    // The kills to film, by their ticks (as montage_read gave them).
    std::vector<long long> killTicks;
    MontageOptions options;
    // The same safety net as Request::serverBaselines.
    std::function<std::vector<std::map<std::string, std::string>>()> serverBaselines;
    // The recording is a game server's own (not from one player's eyes).
    // Every view but "eyes" needs one.
    bool serverRecording = false;
    // The "custom" view's camera points, in the order the camera visits them.
    std::vector<MontageCameraPoint> cameraPath;
    // A PREVIEW (29 Nov 2026): the same kills and the same view, filmed
    // quickly to see what the camera does before the long film. 30 pictures
    // a second at 1280 by 720, an MP4, no layers, no slow stretch for the
    // skins to be painted, into a folder of its own (montage_previews).
    bool preview = false;
};

// Reads a recording and lists every kill the player made in it. Takes a few
// seconds on a long match. The answer is kept, so montage_start straight
// afterwards does not read the recording again.
MontageRecording montage_read(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                              const MontageRequest& request);

// The stretches to film for these kills: each kill gets `before` seconds in
// front and `after` seconds behind, and kills whose stretches touch or overlap
// are filmed as one. In order, never overlapping.
std::vector<Piece> montage_pieces(std::vector<long long> killTicks, double tickRate, double before, double after);

// What stretch number `index` (from 0) is filmed as: "m001_", "m002_"...
std::string montage_prefix(std::size_t index);

// The commands the game runs before montage filming.
std::string montage_cfg_text(const MontageOptions& options);

// The script the game reads beside the recording for montage filming: as
// vdm_text, plus the montage look before each stretch and the field of view
// switched off and on around every scope.
std::string montage_vdm_text(const std::vector<Piece>& pieces,
                             const std::vector<std::pair<long long, long long>>& scopes,
                             const std::string& movieFolder, const MontageOptions& options);

// EVERYTHING THE SCRIPT IS MADE FROM (later on 28 Nov 2026). One of these per
// stretch says whose eyes or which camera it is filmed through.
struct MontageStretch {
    Piece piece;
    // Console commands that pick the view, run just before filming: empty for
    // a player's own recording, "spec_player_by_accountid ...; spec_mode 4"
    // and the like for a server's.
    std::string view;
    // A camera path: points evenly spaced in time from the stretch's first
    // tick to its last. Empty when the view is somebody's eyes.
    std::vector<MontageCameraPoint> path;
};

struct MontageScript {
    std::vector<MontageStretch> stretches;
    std::vector<std::pair<long long, long long>> scopes;
    std::vector<std::pair<long long, int>> fovs;
    double tickRate = 64.0;
    std::string movieFolder;
    MontageOptions options;
    // 0 the footage itself, 1 the depth layer, 2 the layer with the other
    // players left out. 3, 4 and 5 are the plain passes the green screen and
    // gun layers are worked out from (never saved as they are): 3 the players
    // without the gun, 4 neither, 5 both.
    int layer = 0;
    // The pictures a second are fixed from the first tick of the recording,
    // not just while filming, so that every pass of a run with layers lands
    // on exactly the same moments.
    bool steady = false;
    // The wide field of view follows the player's scope (their own eyes).
    // Off for the victim's eyes and for camera shots.
    bool followZoom = true;
    // The player's name as the recording has it, for the kill feed in views
    // where the game does not mark their kills itself. Empty to leave out.
    std::string playerName;
    // "jpg" or "tga" (see film_picture_ending).
    std::string pictureEnding = "jpg";
    // A preview: no slow stretch for the skins to be painted before filming.
    bool quick = false;
};

// The script for all of that. montage_vdm_text above is this with every
// stretch through the player's own eyes.
std::string montage_script_text(const MontageScript& script);

// A camera path through the player's own points: `count` points evenly
// spaced in time, curving smoothly through every point given, turning the
// short way round. Empty when fewer than two points are given.
std::vector<MontageCameraPoint> montage_path_through(const std::vector<MontageCameraPoint>& points, int count);

// The way a camera at `from` must face to look at `at`: pitch (down is
// positive, as the game has it) and yaw, in degrees.
void montage_look_at(const double from[3], const double at[3], double& pitch, double& yaw);

// The ticks each stretch is filmed from and to, in order: a stretch never
// starts before tick 4, nor within five ticks of the one before it ending.
std::vector<std::pair<long long, long long>> montage_film_ticks(const std::vector<MontageStretch>& stretches);

// TILT AND ZOOM (evening of 28 Nov 2026). What is done to a stretch's
// pictures, before anything else, to give the tilt and zoom its camera path
// asks for: ffmpeg filter text ending in a comma, or nothing when the path
// asks for neither. Picture number f (from 0) is `alongStart + f *
// alongPerFrame` of the way along the path. A tilted picture is also zoomed
// in just enough, by the same amount all the way through, that no corner of
// it is ever empty.
std::string montage_transform_filter(const std::vector<MontageCameraPoint>& path, double alongStart,
                                     double alongPerFrame, int width, int height);

// THE CAMERA, FOR 3D PROGRAMS. Where the camera is on each finished picture:
// its place, which way it faces, its tilt, and how wide it sees from side to
// side on a 16:9 picture, in degrees (after any zoom).
struct MontageCameraFrame {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double pitch = 0.0;
    double yaw = 0.0;
    double roll = 0.0;
    double across = 106.26;
};
// One for every `step` filmed pictures (the middle one of each group), `count` in all.
std::vector<MontageCameraFrame> montage_camera_frames(const std::vector<MontageCameraPoint>& path, double alongStart,
                                                      double alongPerFrame, int count, int step, int width,
                                                      int height);
// The same camera as a script After Effects runs (File, Scripts, Run Script
// File) and as one Blender runs (Scripting, Open, Run Script). Each makes a
// camera with a key on every picture.
std::string montage_after_effects_text(const std::string& name, const std::vector<MontageCameraFrame>& frames,
                                       int framesPerSecond, int width, int height);
std::string montage_blender_text(const std::string& name, const std::vector<MontageCameraFrame>& frames,
                                 int framesPerSecond, int width, int height);

// One stretch's video in full (later on 28 Nov 2026): the format, and motion
// blur blended in. `framesOut` is set to how many pictures the video has.
struct MontageEncode {
    std::string prefix;
    int frames = 0;
    int framesPerSecond = 400;
    bool sound = false;
    double lead = 0.0;
    int quality = 0;
    // 0 .mp4 (H.264), 1 .mov (ProRes 422 HQ).
    int format = 0;
    // 0 off, otherwise the finished video's pictures a second.
    int blur = 0;
    std::string output;
    // Done to the pictures first: montage_transform_filter's text (the tilt
    // and zoom of a camera path), or nothing.
    std::string transform;
    // The depth layer: the game's depth picture is stretched into a clear
    // picture of distance as the video is made (12 Dec 2026).
    bool depth = false;
    // MATTES. When `with` is set the video is not made from pictures but from
    // three videos kept from earlier passes: the footage, a plain pass with
    // the thing in it (`with`) and one without (`without`). What differs
    // between the two plain passes is the thing; it is cut out of the footage
    // and laid on plain green.
    std::string footage;
    std::string with;
    std::string without;
    // Late on 29 Nov 2026: the plain passes are filmed `matchSteps` pictures
    // to each of the footage's, and the ones that line up with the footage
    // start at picture `withFirst` of `with` and `withoutFirst` of `without`
    // (montage_match_first works these out). `transform` is done to all
    // three after that.
    int matchSteps = 1;
    int withFirst = 0;
    int withoutFirst = 0;
    // What the filmed pictures are: "jpg" or "tga" (see film_picture_ending).
    std::string pictureEnding = "jpg";
};
std::vector<std::string> montage_video_arguments(const MontageEncode& encode);
std::string montage_depth_filter();
// LINING A PLAIN PASS UP WITH THE FOOTAGE (late on 29 Nov 2026). Both are
// small grey pictures, `width` by `height`, one after another: the footage
// one per filmed picture, the plain pass `steps` per filmed picture. The
// answer is the plain picture the best-matching run starts on (then every
// `steps`-th one), looked for within `reach` of `guess`; the guess itself
// when nothing tells them apart. Only the top part of the picture is
// compared, away from the gun and the kill feed, and only its edges, so the
// plain pass's flatter colours do not matter.
int montage_match_first(const std::vector<unsigned char>& footage, const std::vector<unsigned char>& plain,
                        int width, int height, int steps, int guess, int reach);
// A pass's pictures kept as a video for working a matte out later: every
// colour whole (no thinning of the colour as an ordinary video has), nothing
// resized, the tilt and zoom already done. Uses prefix, frames,
// framesPerSecond, sound, lead, transform and output; `quality` 1 keeps it
// nearer the pictures (for the footage itself).
std::vector<std::string> montage_middle_arguments(const MontageEncode& encode);
// Its output half alone (where it goes and what it is made of), to be put
// after another output's in the same run, so the pictures are read once.
std::vector<std::string> montage_middle_output(const MontageEncode& encode);
// The motion blur filter: every `blend` pictures averaged into one, at
// `finishedRate` a second. Filter text ending in a comma, or nothing for 1.
std::string montage_blur_filter(int blend, int finishedRate);

// What ffmpeg is asked to do to make one stretch's video, run from inside the
// folder of pictures. `lead` seconds are taken off the start of the sound
// first (see sound_lead_seconds). No title card, no ending, nothing resized.
std::vector<std::string> montage_encoder_arguments(const std::string& prefix, int frames, int framesPerSecond,
                                                   bool sound, double lead, int quality, const std::string& output);

// What a stretch's video is called, without ".mp4": "Mirage round 12 AK-47
// 3k 400fps". Only letters, digits, spaces and dashes.
std::string montage_title(const std::string& map, const std::vector<MontageKill>& kills, int framesPerSecond);

// Starts filming and returns straight away; montage_status() says how it is
// going. Returns false, with the reason in montage_status(), when it could
// not even start.
bool montage_start(GameProcess& game, ClientState& state, const GameLaunchSettings& settings,
                   const std::filesystem::path& launcherDir, const MontageRequest& request);

struct MontageStatus {
    // idle, working, filming, encoding, done, failed
    std::string state = "idle";
    std::string message;
    int percent = 0;
    // How many videos have been made so far in this run, and how many
    // stretches there are to film.
    int made = 0;
    int pieces = 0;
    // The folder the footage is in.
    std::string folder;
    // 29 Nov 2026: this run is a preview (see MontageRequest::preview).
    bool preview = false;
    // 29 Nov 2026, THE FILM LIST: which recording of the list is being
    // filmed (from 1) and how many there are; 0 and 0 when it is not a list.
    int queueAt = 0;
    int queueOf = 0;
    // 12 Dec 2026: the film list being filmed was not started from the
    // page's own film list (a frag movie of the one open recording is filmed
    // as a list of one), so the page's list is not to be emptied after it.
    bool solo = false;
};
MontageStatus montage_status();

// THE FILM LIST (29 Nov 2026): several recordings, each with its own kills
// (and its own view and camera points), filmed one after another in the
// background with the same look, so a player can line up their best kills
// from many matches and leave it running. A recording that cannot be filmed
// is passed over and said at the end; the rest carry on. Returns false, with
// the reason in montage_status(), when the list could not even start.
// `labels` name each recording in the summary ("Mirage, 27 Nov").
// True while a film list is being worked through, including the moments
// between one recording finishing and the next starting.
bool montage_queue_running();
bool montage_queue_start(GameProcess& game, ClientState& state, const GameLaunchSettings& settings,
                         const std::filesystem::path& launcherDir, std::vector<MontageRequest> requests,
                         std::vector<std::string> labels, bool solo = false);


// The game's cs_montage folder, or empty when the game's place is not set.
std::filesystem::path montage_folder(const GameLaunchSettings& settings);

// One finished piece of footage, for the Montage page.
struct MontageFile {
    std::string file;
    std::string title;
    long long madeAt = 0;
    long long bytes = 0;
    // A folder of pictures with their sound (format 2), not a video.
    bool pictures = false;
};
// Every piece of footage on this PC, newest first.
std::vector<MontageFile> montage_list(const GameLaunchSettings& settings);

// The full path of footage named by the Montage page, or empty unless it is
// the plain name of a .mp4 or .mov, or of a folder of pictures, that is really
// inside cs_montage.
std::filesystem::path montage_path(const GameLaunchSettings& settings, const std::string& file);

// Deletes one piece of footage.
bool montage_remove(const GameLaunchSettings& settings, const std::string& file);

// Opens Windows' file window on the footage folder, with `file` picked out
// when one is named (the plain name of footage inside cs_montage).
bool montage_show(const GameLaunchSettings& settings, const std::string& file);

// Brings up Windows' "How do you want to open this file?" window for one
// video in the footage folder, so the player picks the program (their editor)
// to send it to. False for a folder of pictures, or when it is not there.
bool montage_open_with(const GameLaunchSettings& settings, const std::string& file);

// The latest preview's videos (in cs_montage\_preview), in the order filmed.
std::vector<MontageFile> montage_previews(const GameLaunchSettings& settings);
// Opens one of them in the PC's own video player.
bool montage_watch_preview(const GameLaunchSettings& settings, const std::string& file);

// CAMERA POINTS FROM THE GAME (29 Nov 2026). The player's own camera points
// are set inside the game instead of typed: the recording opens in the game,
// in front, with two keys bound for the time it is open: K saves the
// camera's spot (the game's spec_pos, with its cheat switch on, which only
// ever applies to a recording being played) and J takes the last one back.
// When the game is closed, the launcher reads the spots out of the game's
// console log and puts the player's own settings file back as it was, so the
// two keys never stay bound.
struct MontageCameraSession {
    // "idle", "open" (the game is open for it), "done" or "failed".
    std::string state = "idle";
    std::string message;
    std::vector<MontageCameraPoint> points;
};
// Opens `playName` (from demos::prepare_to_watch) in the game. False, with
// why, when it could not; the game must be closed and nothing being filmed.
bool montage_camera_start(GameProcess& game, ClientState& state, const GameLaunchSettings& settings,
                          unsigned long long steamId, const std::string& playName, std::string& why);
MontageCameraSession montage_camera_status();
// Puts the player's settings file back if a session's game was left open
// when the launcher closed (the backup is kept until it has been put back).
// Does nothing while the game is open.
void montage_camera_put_right(const GameLaunchSettings& settings, bool gameOpen);
// The spots saved in a stretch of the game's console log: each is the first
// line with five numbers on it after a line saying CS_CAMERA_POINT, and
// CS_CAMERA_UNDO takes the last one back. `missed` counts presses that gave no
// spot (the game refused the command). For the tests.
std::vector<MontageCameraPoint> montage_camera_points_from_console(const std::string& text, int& missed);

// ---------------------------------------------------------------------------
// THE FRAG MOVIE: "MAKE AND EDIT VIDEO" (12 Dec 2026)
//
// MontageOptions::output 3. The Montage Maker films the picked kills as it
// always did (at 240 pictures a second, with the depth layer and the green
// screen layer), and then the launcher edits them into one finished video a
// player can post.
//
// The edit was made again on the evening of 12 Dec 2026, to be cut like a
// real frag movie: the whole movie is laid on a beat (the player's own song's
// when they pick one, see THE PLAYER'S OWN MUSIC below), every kill lands on
// it, the music and the game's own sound take turns (the music dips for each
// shot and stops dead for a cut to the victim's own view as they are shot),
// and the depth and green screen layers are used for the moments a game
// recording alone cannot give: the title standing behind the player, the
// intro turning from depth into the picture, the kill count behind the
// player, the next clip coming in from far to near, the players of the next
// clip coming in first, and the last kill held with the player cut out of a
// grey world.
//
// It takes a long time (every kill is filmed three or four times over, then
// edited), so it is made to be left running, overnight if need be. The
// filmed clips are kept in csgo\cs_montage\_movie with a list of them, so
// the edit can be made again with another look without filming again.
// All of it is in clip_maker_movie.inc and clip_maker_music.inc.

// The finished movie's pictures a second.
constexpr int kMovieRate = 60;

// One kill inside a filmed clip.
struct MovieKill {
    // Seconds from the start of the clip's footage.
    double at = 0.0;
    // The gun (17 Dec 2026): a sniper's bolt is synced to the music.
    std::string weapon;
    // The recording's tick of the kill, and the victim's Steam id (0 for a
    // bot, or not known): a victim's view is matched to its kill by these.
    long long tick = 0;
    unsigned long long victimId = 0;
    bool headshot = false;
    bool wallbang = false;
    bool smoke = false;
    bool noscope = false;
    bool blind = false;
    bool air = false;
};

// A sound worth syncing to the music inside a filmed clip (17 Dec 2026):
// seconds from the start of the clip's footage, what it is (as the
// MontageSoundKind above) and the gun.
struct MovieSound {
    double at = 0.0;
    int kind = kMontageSoundShot;
    std::string weapon;
};

// A moment the edit lines up with the music's beat (17 Dec 2026).
enum MovieSyncKind {
    kMovieSyncKill = 0,  // a kill: always on a beat
    kMovieSyncBolt = 1,  // a sniper's bolt going home after a shot
    kMovieSyncMag = 2,   // a reload's magazine going in
};
struct MovieSync {
    double at = 0.0;     // seconds from the start of the clip's footage
    int kind = kMovieSyncKill;
    int kill = -1;       // which of the clip's kills, for a kill
};

// One filmed clip: its footage and its layers (file names; empty when a
// layer was not filmed), and what happens in it.
struct MovieClip {
    std::string footage;
    std::string depth;
    std::string green;
    // The players-through-walls layer (17 Dec 2026), when it was filmed:
    // every other player drawn plain white on black whatever is in front of
    // them (not the player's own hands or gun). Empty when it was not filmed.
    std::string xray;
    double seconds = 0.0;
    int framesPerSecond = 240;
    int width = 1920;
    int height = 1080;
    std::string map;
    long long round = 0;
    // The round was a clutch the player won, alone against this many.
    long long versus = 0;
    std::vector<MovieKill> kills;
    // Every gunshot and reload inside the footage (17 Dec 2026).
    std::vector<MovieSound> sounds;
    // THE SOUND SYNC POINTS (17 Dec 2026), worked out by the edit from the
    // sounds above and the footage's own sound (movie_sync_points): the
    // moments the music's beat is lined up with. Not saved in the list.
    std::vector<MovieSync> syncs;
    // GLITCHES (17 Dec 2026): stretches of a few pictures, in seconds of the
    // footage, where the game's camera jumped somewhere else and came back.
    // They are left out of the movie (the picture before is held). Found by
    // movie_glitches; not saved in the list.
    std::vector<std::pair<double, double>> glitches;
    // A VICTIM'S VIEW (the evening of 12 Dec 2026): footage of a kill through
    // the eyes of the player who was killed, filmed only to be cut to for a
    // moment. `kills` then holds that one kill (at, tick) as the killer made it.
    bool victim = false;
};

// The sync points of a clip (17 Dec 2026): its kills, each pinned to its
// gunshot in the footage's sound, every sniper bolt after a shot (AWP, SSG
// 08) and every magazine going in. `mono` is the footage's sound, one
// channel at `rate` a second; empty gives the kills alone.
std::vector<MovieSync> movie_sync_points(const MovieClip& clip, const std::vector<float>& mono, int rate);
// The glitches in a video, from its pictures shrunk to width by height grey
// dots (one byte each, picture after picture): runs of at most 0.07 s that
// look nothing like the pictures either side of them, while those two look
// alike. Each is [first picture's time, the time of the picture after it).
std::vector<std::pair<double, double>> movie_glitches(const std::vector<unsigned char>& pictures, int width, int height,
                                                      double framesPerSecond);

// How good a clip is, for putting the clips in order.
int movie_clip_score(const MovieClip& clip);

// The order the clips are shown in, as places in `clips`. 0: the second best
// first (the hook), then the rest from weakest to strongest, the best last.
// 1: as they were filmed.
std::vector<std::size_t> movie_order(const std::vector<MovieClip>& clips, int order);

// A stretch of a clip's footage played at one speed: from and to in the
// footage's own seconds, and the second of the finished movie it starts on.
struct MovieSegment {
    double from = 0.0;
    double to = 0.0;
    double speed = 1.0;
    double out = 0.0;
};

// THE EDIT, PLANNED (the evening of 12 Dec 2026). The whole movie is laid on
// a grid of beats: the player's song's, or a steady 128 a minute without
// one. Every kill lands on a beat (the big ones on the first beat of a bar),
// each clip starts on the first beat of a bar, and every shot of the movie
// is one ffmpeg run, made from one clip (or two, for a change between clips).
enum MovieShotKind {
    kMovieShotIntro = 0,   // the first clip's run up, slow, through its depth, under the title
    kMovieShotClip = 1,    // a clip as it is cut
    kMovieShotVictim = 2,  // a victim's view of a kill, cut to for two beats
    kMovieShotChange = 3,  // one beat going from one clip to the next
    kMovieShotFreeze = 4,  // the last kill held, the player cut out, "3K" behind them
    kMovieShotOutro = 5,   // the players alone on black, with the credit
};

struct MovieShot {
    int kind = kMovieShotClip;
    // Whose footage: a place in the clips given to movie_plan. A change
    // also has the clip it comes from.
    std::size_t clip = 0;
    std::size_t from = 0;
    // The movie seconds it covers (whole pictures, kMovieRate a second).
    double start = 0.0;
    double end = 0.0;
    // A change: 0 the depth wipe, 1 the players first, 2 the push through.
    int style = 0;
    // The freeze: how many kills the clip had.
    int count = 0;
};

// A kill as the movie shows it: the movie second it lands on (a beat), how
// big a moment it is (0, 1 or 2), and which of the clip's kills it is.
struct MovieKillMark {
    std::size_t clip = 0;
    double at = 0.0;
    int weight = 0;
    int number = 1;
    int of = 1;
    // Which of its clip's kills it is (a place in MovieClip::kills), or -1.
    int kill = -1;
    // Through a wall (17 Dec 2026, master edit: the X-ray is kept for these).
    bool wallbang = false;
    // WHERE THE WORD GOES (17 Dec 2026, master edit): the middle of the
    // kill's count word as a part of the picture's width and height, put
    // where the killed player and their fall are not (movie_make measures
    // that from the layers). Below 0 when not measured: beside the crosshair.
    double wordX = -1.0;
    double wordY = -1.0;
};

// What the sound does when (movie seconds): the mix follows these.
enum MovieSoundKind {
    kMovieSoundIntro = 0,   // before the drop: the song held back, the game quiet
    kMovieSoundKill = 1,    // the song dips and the shot comes through
    kMovieSoundSlow = 2,    // slow motion: the song muffled, the game's sound slowed
    kMovieSoundVictim = 3,  // the victim's view: the song stops, only the game
    kMovieSoundFreeze = 4,  // the last kill held: the song alone
    kMovieSoundChange = 5,  // between clips
    kMovieSoundOutro = 6,   // the end: the song fades out
};
struct MovieSoundMoment {
    int kind = kMovieSoundKill;
    double from = 0.0;
    double to = 0.0;
};

struct MoviePlan {
    // Seconds a beat, and the second the intro ends and the action starts
    // (the first beat of a bar).
    double beat = 0.5;
    double drop = 0.0;
    // The edit's length, without the logo ending.
    double seconds = 0.0;
    // For every clip given to movie_plan (victims' views too): where its
    // footage is shown in the movie, in order. Empty for a clip not used.
    std::vector<std::vector<MovieSegment>> times;
    std::vector<MovieShot> shots;
    std::vector<MovieKillMark> kills;
    std::vector<MovieSoundMoment> sound;
    // HYPE (look 3): the mix adds its own hits (a deep boom on the kills and
    // the drop, a rush of air into the drop and each change).
    bool hype = false;
};

// The plan of the whole movie. `clips` may hold victims' views (victim
// true) besides the clips themselves; `order` names only clips, in the order
// they are shown. `beat` is the song's (seconds a beat, 0.3 to 1.0).
MoviePlan movie_plan(const std::vector<MovieClip>& clips, const std::vector<std::size_t>& order,
                     const MontageOptions& options, double beat);

// The footage second shown at a movie second, by a clip's times (the
// nearest stretch when the movie second falls outside them).
double movie_source_at(const std::vector<MovieSegment>& times, double movieSecond);

// What ffmpeg is asked to do to make one shot, run in the edit folder (the
// clips' files named as `clips` has them, relative to it, with the font
// movie_bold.otf and the shot's words in shot_<n>_*.txt beside it). `level`
// 0 uses every layer, 1 the footage alone, still edited, 2 cuts only.
std::vector<std::string> movie_shot_arguments(const MoviePlan& plan, std::size_t shot,
                                              const std::vector<MovieClip>& clips, const MontageOptions& options,
                                              int level, const std::string& output);
// The words a shot draws, as file name and text: written beside it first.
std::vector<std::pair<std::string, std::string>> movie_shot_words(const MoviePlan& plan, std::size_t shot,
                                                                  const std::vector<MovieClip>& clips,
                                                                  const MontageOptions& options,
                                                                  const std::string& player);

// THE PLAYER'S OWN MUSIC (the evening of 12 Dec 2026).
//
// The song is read as plain sound (by ffmpeg) and its beat found here: how
// fast it goes, where every bar starts, and how loud every bar is. The movie
// is cut to that beat and laid over the loud part of the song, with its drop
// on the movie's first kill. Then the song and the game's own sound take
// turns: the song dips for each shot, stops for a victim's view, is muffled
// in slow motion and carries a held last kill alone.
struct MusicBeats {
    bool ok = false;
    double seconds = 0.0;
    double bpm = 0.0;
    // Seconds a beat, and the second of the song's first bar.
    double beat = 0.0;
    double first = 0.0;
    // How loud every bar is from `first` on, the loudest 1.
    std::vector<double> bars;
    // THE DROP FINDER (17 Dec 2026): how much bass (under about 120 a
    // second) every beat of the song has, the most 1, the first beat at
    // `beatZero` (a beat of the same grid as `first`, at the song's start).
    double beatZero = 0.0;
    std::vector<double> beatBass;
};
// `mono` is the song at `rate` samples a second, one channel.
MusicBeats music_analyse(const std::vector<float>& mono, int rate);
// The second of the song the movie starts on: always the start of a bar,
// picked so the movie's drop (`drop` seconds in) comes where the song gets
// loud, and the `seconds` the movie lasts are the song's loud part.
double music_pick_start(const MusicBeats& beats, double drop, double seconds);
// The finished sound: the game's sound and the song (both two channels,
// side by side, at `rate`), the song from `songStart`, mixed by the plan.
std::vector<float> music_mix(const std::vector<float>& game, const std::vector<float>& song, double songStart,
                             int rate, const MoviePlan& plan, double seconds);
// A plain 16-bit WAV file of two channels.
bool music_write_wav(const std::filesystem::path& file, const std::vector<float>& stereo, int rate);

// The player's songs: csgo\cs_montage\_music.
std::filesystem::path movie_music_folder(const std::filesystem::path& montageFolder);

// A song the player picked (montage/pick-music): copied into the songs
// folder under a plain name, and its beat found, so the page can say what it
// is before anything is filmed.
struct MusicPick {
    bool ok = false;
    // The file name in the songs folder (MontageOptions::movieMusic).
    std::string file;
    std::string message;
    double seconds = 0.0;
    double bpm = 0.0;
};
MusicPick montage_music_pick(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                             const std::filesystem::path& song);

// The logo ending, and the join (from a list of the pieces).
std::vector<std::string> movie_ending_arguments(int width, int height, const std::string& logo,
                                                const std::string& output);
std::vector<std::string> movie_join_arguments(const std::string& list, const std::string& output);

// The list of filmed clips kept beside them, and read back.
std::string movie_project_text(const std::vector<MovieClip>& clips, const std::string& player);
bool movie_project_from(const std::string& text, std::vector<MovieClip>& clips, std::string& player);

// How the kills of a movie are filmed, whatever else the page asked for.
MontageOptions movie_film_options(const MontageOptions& options);

// A recording's kills split into runs of filming that each hold no more than
// `longestSeconds` of footage. Kills filmed as one stretch stay together.
std::vector<std::vector<long long>> movie_split_ticks(std::vector<long long> ticks, double tickRate, double before,
                                                      double after, double longestSeconds);

struct MovieResult {
    bool ok = false;
    // The finished video's name in the footage folder.
    std::string file;
    // What the page is told.
    std::string message;
    int kills = 0;
    double seconds = 0.0;
    // Clips that had to be made with fewer effects.
    int plain = 0;
    // Clips whose depth layer, or green screen layer, was not what it should
    // be and was left out of the edit (see movie_depth_usable).
    int noDepth = 0;
    int noPlayers = 0;
};
// The edit itself: `clips` (file names inside `parts`) into one video in
// `outFolder`. Takes minutes to hours; says how far it is in montage_status().
MovieResult movie_make(const std::filesystem::path& launcherDir, const std::filesystem::path& outFolder,
                       const std::filesystem::path& parts, const std::vector<MovieClip>& clips,
                       const MontageOptions& options, const std::string& player);

// IS THE LAYER WHAT IT SHOULD BE? Small pictures of a layer's video, one
// after another, kMovieSampleWidth by kMovieSampleHeight, red green blue.
// A depth layer is a grey picture of distance; a green screen layer is a
// small part of the picture (the players) on plain green in every picture
// but the odd one. The edit leaves out a layer that is neither.
constexpr int kMovieSampleWidth = 32;
constexpr int kMovieSampleHeight = 18;
bool movie_depth_usable(const std::vector<unsigned char>& pictures);
bool movie_green_usable(const std::vector<unsigned char>& pictures);

// The last movie's filmed clips, if they are still on this PC.
struct MovieParts {
    bool there = false;
    long long bytes = 0;
    int clips = 0;
};
MovieParts movie_parts(const GameLaunchSettings& settings);
// Deletes them. False while anything is being filmed or edited.
bool movie_parts_remove(const GameLaunchSettings& settings);
// Edits the last movie's filmed clips again, with these settings. Returns at
// once; montage_status() says how it is going.
bool movie_again(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                 const MontageOptions& options);

// For the tests on Linux only, which have no game window to type into: what
// "type this into the filming game's console" does there. Left empty in the
// launcher, and never used on Windows.
extern std::string (*g_filmConsoleForTests)(unsigned long processId, const std::string& text);

}  // namespace clips
}  // namespace cs
