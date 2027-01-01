#pragma once

// The Demos page (10 Nov 2026, Misc menu): every match recording on this PC,
// opened straight into the game with one press, and made into a highlight
// clip from the same list.
//
// Where recordings are looked for:
//   csgo\cs_recordings   the recordings the game saves of every match on this
//                        PC (GameLaunchSettings::recordMatches).
//   csgo                 loose .dem files at the top of the game's csgo
//                        folder, where people put recordings they downloaded
//                        or were sent (a game server's GOTV recording, say).
//
// WATCHING. A recording is played with the game's own "playdemo". When the
// game this launcher started is open, it is told to play it through its
// window (the same way it is told to join a match); otherwise the game is
// started with +playdemo on its start-up line. Before that the recording is
// made safe to play, the same way a clip is (clip_maker.hpp):
//   - commands saved inside it that would close or change the game (a screen
//     size change mid-match, say) are blanked out in a copy,
//   - a table list the game saved empty is left out of the copy,
//   - the team menu that would sit over the whole recording is closed,
//   - starting values the game saved without their details are filled in
//     from the game server's own recording when the host has it.
// The copy goes in csgo\cs_recordings\_watch, and only the latest is kept.
// The recording itself is never changed.

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace cs {

struct GameLaunchSettings;

namespace demos {

// What the start of a .dem file says about it (its fixed 1072 byte header).
struct Header {
    bool ok = false;
    std::string server;   // the server's name or address
    std::string client;   // whose game made it ("GOTV" for a server's own recording)
    std::string map;      // "de_mirage"
    double seconds = 0.0; // how long it runs; 0 while the game is still writing it
    long long ticks = 0;
    long long frames = 0;
};

// Reads the header of a recording. ok is false when it is not a recording.
Header read_header(const std::filesystem::path& file);

// The same from the first bytes of a file, for the tests.
Header parse_header(const std::string& bytes);

// One recording, for the Demos page.
struct DemoFile {
    // Its place inside the game's csgo folder, with forward slashes:
    // "cs_recordings/2026-11-10_20-15_de_mirage.dem" or "match.dem". This is
    // what the page sends back to name it.
    std::string file;
    // "Mirage", from the map.
    std::string title;
    std::string map;
    // Whose game made it, and the server it was played on.
    std::string player;
    std::string server;
    double seconds = 0.0;
    double tickRate = 0.0;
    // When it was played (unix seconds): from its name when the game named
    // it, otherwise when the file was last written.
    long long playedAt = 0;
    // When the file was last written (unix seconds): when the match ended.
    long long endedAt = 0;
    long long bytes = 0;
    // Saved on this PC by the launcher's match recording (in cs_recordings).
    bool own = false;
    // A game server's own recording (made by GOTV).
    bool gotv = false;
    // The game is still writing it (a match going on right now).
    bool writing = false;
};

// The game's csgo folder, or empty when the game's place is not set.
std::filesystem::path csgo_folder(const GameLaunchSettings& settings);

// Every recording on this PC, newest first. Reads only the headers.
std::vector<DemoFile> list(const GameLaunchSettings& settings);

// The full path of a recording named by the page, or empty unless it is a
// .dem file really in one of the two folders above. Nothing else is accepted,
// so the page can never name some other file.
std::filesystem::path demo_path(const GameLaunchSettings& settings, const std::string& file);

// Whether `file` is a name demo_path() would accept, without looking at the
// disk. For the tests.
bool plain_demo_name(const std::string& file);

// What "playdemo" is given for a recording inside csgo: its place without
// ".dem", with forward slashes. Empty when it is not inside csgo.
std::string play_name(const std::filesystem::path& csgo, const std::filesystem::path& recording);

// A recording made ready to watch (see WATCHING above).
struct Prepared {
    bool ok = false;
    // What to put after "playdemo".
    std::string playName;
    // Why not, when ok is false.
    std::string error;
    // Something the player should know (the recording may stop part way).
    std::string note;
};

// Asks the host for the game server's starting values for this recording's
// match; the same as a clip's (clips::Request::serverBaselines).
using BaselineAsker = std::function<std::vector<std::map<std::string, std::string>>()>;

Prepared prepare_to_watch(const GameLaunchSettings& settings, const std::filesystem::path& recording,
                          const BaselineAsker& askServer);

// When a file was last written (unix seconds); for a recording, when its
// match ended. 0 when it cannot be read.
long long ended_at(const std::filesystem::path& file);

// Deletes a recording (and a copy made to watch it, if any).
bool remove_demo(const GameLaunchSettings& settings, const std::string& file);

// Opens Windows' file window with that recording picked out.
bool show_in_folder(const std::filesystem::path& recording);

}  // namespace demos
}  // namespace cs
