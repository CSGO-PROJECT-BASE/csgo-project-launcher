#pragma once

// ---------------------------------------------------------------------------
// Spotting an invitation code in a piece of text (22 Dec 2026).
//
// The sign-up screen pastes the code by itself when the player has copied
// it, and takes it out of a whole copied Discord message. Codes are made by
// generate_invite_code (inventory_manager_internal.hpp): 12 characters from
// 23456789ABCDEFGHJKLMNPQRSTUVWXYZ in three groups of four joined by dashes,
// "ABCD-EFGH-JKLM", always in capitals.
//
// Review round 2 (23 Dec 2026): ordinary words must never pass for a code
// ("lets make that game later" used to give LETS-MAKE-THAT). So:
//   - Inside a longer text, only the real shape counts: capitals, with both
//     dashes, at least one digit (words have none; about 3 real codes in 100
//     have none either, and those still work copied on their own), standing
//     on its own (not part of a longer run of letters, digits or dashes).
//   - When the whole copied text is nothing but one code (spaces round it
//     allowed), small letters and a missing pair of dashes are forgiven too,
//     because then it was clearly copied to be a code.
//   - Spaces between the groups are never taken.
// find_invite_code returns the code in "ABCD-EFGH-JKLM" form, or "" when the
// text holds none, or more than one different one. Nothing else about the
// clipboard ever leaves this function: the launcher only hands the page what
// this returns.
// ---------------------------------------------------------------------------

#include <cctype>
#include <string>

namespace cs {
namespace invite_code_text {

inline bool is_code_char(char c, bool capitalsOnly)
{
    if (c >= '2' && c <= '9') {
        return true;
    }
    if (!capitalsOnly) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return c >= 'A' && c <= 'Z' && c != 'I' && c != 'O';
}

// Plain letters, digits, dashes and underscores join onto a code.
inline bool is_joining_char(char c)
{
    const unsigned char u = static_cast<unsigned char>(c);
    return u < 0x80 && (std::isalnum(u) != 0 || c == '-' || c == '_');
}

inline std::string trimmed(const std::string& text)
{
    std::size_t from = 0;
    std::size_t to = text.size();
    while (from < to && std::isspace(static_cast<unsigned char>(text[from]))) {
        ++from;
    }
    while (to > from && std::isspace(static_cast<unsigned char>(text[to - 1]))) {
        --to;
    }
    return text.substr(from, to - from);
}

// The whole text is one code: "ABCD-EFGH-JKLM" or "ABCDEFGHJKLM", any case.
// needDashes (23 Dec 2026): the launcher reading the clipboard by itself only
// takes the dashed shape, so a copied 12-letter password never shows up.
inline std::string whole_code(const std::string& text, bool needDashes = false)
{
    std::string letters;
    if (text.size() == 14 && text[4] == '-' && text[9] == '-') {
        letters = text.substr(0, 4) + text.substr(5, 4) + text.substr(10, 4);
    } else if (text.size() == 12 && !needDashes) {
        letters = text;
    } else {
        return std::string();
    }
    std::string code;
    for (std::size_t i = 0; i < letters.size(); ++i) {
        if (!is_code_char(letters[i], false)) {
            return std::string();
        }
        code.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(letters[i]))));
        if (i == 3 || i == 7) {
            code.push_back('-');
        }
    }
    return code;
}

// Finds an invite code in whatever a player pasted.
inline std::string find_invite_code(const std::string& text, bool needDashes = false)
{
    if (text.size() > 4000) {
        return std::string();  // not something a person copied a code from
    }
    const std::string whole = whole_code(trimmed(text), needDashes);
    if (!whole.empty()) {
        return whole;
    }
    std::string found;
    for (std::size_t at = 0; at + 14 <= text.size(); ++at) {
        if (at > 0 && is_joining_char(text[at - 1])) {
            continue;
        }
        bool ok = true;
        bool digit = false;
        for (std::size_t i = 0; i < 14 && ok; ++i) {
            ok = (i == 4 || i == 9) ? text[at + i] == '-' : is_code_char(text[at + i], true);
            digit = digit || (text[at + i] >= '2' && text[at + i] <= '9');
        }
        if (!ok || !digit || (at + 14 < text.size() && is_joining_char(text[at + 14]))) {
            continue;
        }
        const std::string code = text.substr(at, 14);
        if (!found.empty() && found != code) {
            return std::string();  // two different codes: not clear which
        }
        found = code;
        at += 13;
    }
    return found;
}

}  // namespace invite_code_text
}  // namespace cs
