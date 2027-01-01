#pragma once

// ---------------------------------------------------------------------------
// csgoproject://invite/<CODE> (22 Dec 2026).
//
// The website's verify page (for players who cannot use Discord) links here,
// and the installer registers the address for this install's launcher
// (installer engine_registry.cpp). Everything that arrives through it is
// untrusted: only an address of exactly this shape, at most kMaxLinkLength
// long, with one code in our exact pattern and nothing after it, is taken.
// Nothing in it is run or opened. The code is only ever put in the sign-up
// box and shown; the player presses the button. A signed-in launcher drops it.
//
// The launcher that is started by the link writes the code to a small file
// in the player's own folder (pending_invite.txt) and, when a launcher is
// already open, leaves it to that one, which picks it up within two seconds.
// A file older than kPendingSeconds is ignored and removed.
// ---------------------------------------------------------------------------

#include <cctype>
#include <string>

namespace cs {
namespace invite_link {

constexpr std::size_t kMaxLinkLength = 64;
constexpr long long kPendingSeconds = 30 * 60;
constexpr const char* kPrefix = "csgoproject://invite/";

inline bool code_char(char c)
{
    const char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return (u >= '2' && u <= '9') || (u >= 'A' && u <= 'Z' && u != 'I' && u != 'O');
}

// The code in "ABCD-EFGH-JKLM" form, or "" when the address is anything else.
inline std::string code_from_link(const std::string& link)
{
    if (link.size() > kMaxLinkLength) {
        return std::string();
    }
    const std::string prefix = kPrefix;
    if (link.size() < prefix.size()) {
        return std::string();
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(link[i])) != prefix[i]) {
            return std::string();
        }
    }
    std::string rest = link.substr(prefix.size());
    if (!rest.empty() && rest.back() == '/') {
        rest.pop_back();  // browsers sometimes add one
    }
    std::string code;
    std::size_t i = 0;
    for (int group = 0; group < 3; ++group) {
        if (group > 0 && i < rest.size() && rest[i] == '-') {
            ++i;
        }
        for (int n = 0; n < 4; ++n) {
            if (i >= rest.size() || !code_char(rest[i])) {
                return std::string();
            }
            code.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(rest[i]))));
            ++i;
        }
        if (group < 2) {
            code.push_back('-');
        }
    }
    if (i != rest.size()) {
        return std::string();  // anything after the code: not ours
    }
    return code;
}

// What the pending file holds: "<epoch seconds> <code>". The code, or "" when
// the line is not that, or is older than kPendingSeconds (or from the future).
inline std::string code_from_pending(const std::string& line, long long now)
{
    const std::size_t space = line.find(' ');
    if (space == std::string::npos || space == 0 || space > 12) {
        return std::string();
    }
    long long at = 0;
    for (std::size_t i = 0; i < space; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(line[i]))) {
            return std::string();
        }
        at = at * 10 + (line[i] - '0');
    }
    if (at > now + 60 || now - at > kPendingSeconds) {
        return std::string();
    }
    std::string code = line.substr(space + 1);
    while (!code.empty() && (code.back() == '\r' || code.back() == '\n' || code.back() == ' ')) {
        code.pop_back();
    }
    return code_from_link(std::string(kPrefix) + code) == code ? code : std::string();
}

}  // namespace invite_link
}  // namespace cs
