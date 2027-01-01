#pragma once

// ---------------------------------------------------------------------------
// The state dump -- what the launcher looked like at a moment worth recording.
//
// This exists because of the shape of the bug reports. They arrive as "it
// froze after I clicked Play" or "my knife disappeared", and the log that comes
// with them records what HAPPENED without recording what was TRUE. A frozen
// launcher on a machine with no WebView2 runtime, no Steam session and an
// unreachable community host produces the same click trace as one on a
// perfectly healthy machine; the difference is entirely in facts that were
// never written down.
//
// So each session file opens with a full picture: the machine, the build, every
// config file that was read, which backend was selected and whether it
// answered, who is signed in, how many items they hold, where the game folder
// is and whether the launcher can write to it. Reading the top of the file
// should make the middle of it make sense.
//
// It is its own feature file rather than a function inside launcher_log.cpp
// because it depends on the whole application core -- AppHost, ClientState, the
// inventory manager, the settings structs -- and the logger deliberately
// depends on nothing. Keeping that boundary means the logger can be linked into
// a test binary, and means adding a new field to the dump never touches the
// code that writes files.
// ---------------------------------------------------------------------------

#include <string>

namespace cs {

class AppHost;

/**
 * Writes the opening picture: machine, build, configuration, backend, session,
 * inventory, game folder.
 *
 * Call it once the local phase of startup has finished -- after Steam identity
 * and the config files, before the window starts taking clicks. Calling it
 * earlier records a launcher that has not decided anything yet, which is a
 * picture of nothing.
 *
 * Takes a non-const reference because AppHost's accessors for the inventory
 * manager and the local coordinator are non-const. Nothing here writes; the
 * signature is honest about the accessors rather than const_cast-ing past them.
 *
 * `phase` names the moment ("startup", "backend ready", ...) so a file with
 * more than one dump in it can be read.
 */
void log_launcher_state(AppHost& host, const std::string& phase);

/**
 * The closing picture: what changed over the run.
 *
 * Deliberately shorter than the opening one. The questions at the end of a
 * session are "was anybody signed in when it went", "how much did they have",
 * and "was the backend still up" -- not the machine's screen resolution, which
 * has not moved.
 */
void log_launcher_shutdown_state(AppHost& host, const std::string& reason);

/**
 * Machine and process facts only: OS build, memory, DPI, executable path,
 * command line, WebView2 runtime.
 *
 * Split out because main.cpp wants these BEFORE an AppHost exists. A launcher
 * that dies during coordinator bootstrap never constructs one, and those are
 * exactly the runs where knowing the machine matters most.
 */
void log_environment_report();

}  // namespace cs
