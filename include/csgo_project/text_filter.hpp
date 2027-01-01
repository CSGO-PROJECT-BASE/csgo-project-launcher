#pragma once
// ---------------------------------------------------------------------------
// A small, conservative profanity check for player-authored labels that are
// shown to EVERYONE: team names, team tags, "looking for a team" notes.
//
// The work order assumed an existing bio/name filter; there was none (bios
// are trimmed and length-capped, nothing more). This is that filter, kept
// deliberately narrow: slurs and the handful of words no community wants on
// a leaderboard. It is not a content policy -- admins can rename a team or
// clear a note regardless -- it is the check that stops the obvious one from
// being typed in the first place.
//
// Matching: the text is lower-cased, common look-alike substitutions undone
// (0->o, 1->i, 3->e, 4->a, 5->s, 7->t, @->a, $->s), and everything that is
// not a letter removed, so "N1gg3r", "n.i.g.g.e.r" and "NIGGER" all reduce to
// the same string. Entries marked `anywhere` match as substrings; the rest
// must match a whole run of letters, because "ass" is also in "bass" and
// "class".
//
// Header-only so tools/ can test it.
// ---------------------------------------------------------------------------

#include <cctype>
#include <string>
#include <vector>

namespace cs {
namespace text_filter {

struct Entry {
    const char* word;   // already normalised: lower-case letters only
    bool anywhere;      // substring match (true) or whole-word (false)
};

// clang-format off
inline const Entry kBlocked[] = {
    {"nigger", true}, {"nigga", true}, {"faggot", true}, {"fagot", true}, {"fag", false}, {"kike", false},
    {"spic", false}, {"chink", true}, {"gook", false}, {"wetback", true}, {"tranny", true},
    {"retard", true}, {"cunt", true}, {"rapist", true}, {"raper", false}, {"hitler", true},
    {"nazi", false}, {"kkk", false}, {"pedo", false}, {"paedo", false}, {"pedophile", true},
    {"whore", false}, {"slut", false}, {"coon", false}, {"beaner", true}, {"raghead", true},
    {"towelhead", true}, {"dyke", false}, {"jihad", false}, {"isis", false},
};
// clang-format on

/** Lower-case letters only, look-alikes undone. */
inline std::string normalise(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text) {
        char mapped = 0;
        switch (c) {
        case '0': mapped = 'o'; break;
        case '1': case '!': case '|': mapped = 'i'; break;
        case '3': mapped = 'e'; break;
        case '4': case '@': mapped = 'a'; break;
        case '5': case '$': mapped = 's'; break;
        case '7': mapped = 't'; break;
        default:
            if (std::isalpha(c)) {
                mapped = static_cast<char>(std::tolower(c));
            } else if (c == ' ' || c == '_' || c == '-' || c == '.') {
                mapped = ' ';
            }
            break;
        }
        if (mapped != 0) {
            out.push_back(mapped);
        }
    }
    return out;
}

/**
 * True when `text` contains a blocked word; `matchOut` names it so the
 * refusal can say which (to the player who typed it, who already knows).
 */
inline bool contains_blocked_word(const std::string& text, std::string& matchOut)
{
    matchOut.clear();
    const std::string spaced = normalise(text);
    std::string joined;
    joined.reserve(spaced.size());
    for (char c : spaced) {
        if (c != ' ') {
            joined.push_back(c);
        }
    }
    // Whole words: the runs of letters between separators, and the fully
    // joined string too (so "s l u t" is caught as a word).
    std::vector<std::string> words;
    {
        std::string current;
        for (char c : spaced) {
            if (c == ' ') {
                if (!current.empty()) words.push_back(current);
                current.clear();
            } else {
                current.push_back(c);
            }
        }
        if (!current.empty()) words.push_back(current);
        words.push_back(joined);
    }
    for (const Entry& entry : kBlocked) {
        const std::string word = entry.word;
        if (entry.anywhere) {
            if (joined.find(word) != std::string::npos) {
                matchOut = word;
                return true;
            }
        } else {
            for (const std::string& candidate : words) {
                if (candidate == word) {
                    matchOut = word;
                    return true;
                }
            }
        }
    }
    return false;
}

}  // namespace text_filter
}  // namespace cs
