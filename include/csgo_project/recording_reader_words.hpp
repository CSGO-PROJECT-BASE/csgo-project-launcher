#pragma once

// What the recording reader (assets\tools\cs-clip.exe, built from
// plugin\tools\demo-stats) says when it cannot use a recording, in words a
// player may see (20 Dec 2026).
//
// The reader answers with its own plain sentences for the things a player can
// understand, and with the bare fault of the program for everything else, such
// as "unexpected EOF: demo stream ended unexpectedly" for a recording that was
// cut short. Only the plain sentences go to the page. Anything else becomes
// one plain sentence, and the fault goes to the launcher log.
//
// The pages translate these sentences: ui/src/recordingErrors.ts finds them by
// their English words in tools/i18n_catalog.json (the rec.* entries), so the
// words here, there and in the reader must stay the same.
// tools/run_recording_words_tests.sh checks that they do.

#include <string>

namespace cs::recording_reader {

inline constexpr const char* kUnreadable =
    "This recording could not be read. It may have been cut short or damaged.";
inline constexpr const char* kNotInIt =
    "You are not in this recording (nobody in it has your Steam account or your username).";
inline constexpr const char* kNoHighlight = "No highlight was found for you in this recording.";
inline constexpr const char* kNoRounds = "No finished rounds were found in this recording.";

inline std::string words_for_player(const std::string& said)
{
    for (const char* known : {kNotInIt, kNoHighlight, kNoRounds}) {
        if (said == known) {
            return said;
        }
    }
    return kUnreadable;
}

// The reader's fault as one line of the log, of a sensible length.
inline std::string words_for_log(const std::string& said, int exitCode)
{
    std::string line = said.substr(0, 300);
    for (char& c : line) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) {
            c = ' ';
        }
    }
    return (line.empty() ? std::string("it gave no reason") : line) + " (exit code " + std::to_string(exitCode) + ")";
}

}  // namespace cs::recording_reader
