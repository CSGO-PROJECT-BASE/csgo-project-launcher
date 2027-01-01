#pragma once

// Player socials (19 Nov 2026): the social media accounts a player links on
// the launcher's Misc, Socials page, shown on their profile so others can
// find them.
//
// Only the account name is kept, never a whole web address. The launcher
// turns a pasted address into the name before saving, and builds the address
// again when it shows the link (ui/src/socials.ts). That way a profile can
// only ever link to the real site, never to somewhere else dressed up as it.
//
// Stored in players.socials as "site=name;" pieces. Discord and Patreon are
// not kept here: Discord is linked from Settings, Patreon on the website.
//
// Plain text handling with no Windows in it, so the host and the launcher use
// the same code.

#include <cctype>
#include <string>

namespace cs {

// The sites, in the order the page shows them.
inline const char* const* player_social_sites()
{
    static const char* const kSites[] = {"youtube", "twitch", "tiktok", "kick", "x", "instagram", "facebook", nullptr};
    return kSites;
}

inline bool player_social_site_ok(const std::string& site)
{
    for (const char* const* at = player_social_sites(); *at != nullptr; ++at) {
        if (site == *at) {
            return true;
        }
    }
    return false;
}

namespace social_detail {

inline bool all_of_chars(const std::string& text, std::size_t from, const char* extra)
{
    for (std::size_t i = from; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        bool ok = std::isalnum(c) != 0;
        for (const char* e = extra; !ok && *e != '\0'; ++e) {
            ok = c == static_cast<unsigned char>(*e);
        }
        if (!ok) {
            return false;
        }
    }
    return true;
}

}  // namespace social_detail

// Whether `name` is an account name this site can have. Empty is allowed and
// means "not linked".
inline bool player_social_name_ok(const std::string& site, const std::string& name)
{
    if (name.empty()) {
        return true;
    }
    if (site == "youtube" && name.rfind("channel/", 0) == 0) {
        const std::size_t length = name.size() - 8;
        return length >= 10 && length <= 40 && social_detail::all_of_chars(name, 8, "_-");
    }
    if (site == "facebook" && name.rfind("profile.php?id=", 0) == 0) {
        const std::size_t length = name.size() - 15;
        return length >= 5 && length <= 20 && social_detail::all_of_chars(name, 15, "") &&
               name.find_first_not_of("0123456789", 15) == std::string::npos;
    }
    return name.size() <= 60 && social_detail::all_of_chars(name, 0, "._-");
}

// Reads "site=name;" pieces into `out(site, name)` calls, skipping anything
// that is not a known site with an acceptable name.
template <typename Fn>
void each_player_social(const std::string& text, Fn out)
{
    std::size_t from = 0;
    while (from < text.size()) {
        std::size_t to = text.find(';', from);
        if (to == std::string::npos) {
            to = text.size();
        }
        const std::string piece = text.substr(from, to - from);
        from = to + 1;
        const std::size_t equals = piece.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const std::string site = piece.substr(0, equals);
        const std::string name = piece.substr(equals + 1);
        if (player_social_site_ok(site) && !name.empty() && player_social_name_ok(site, name)) {
            out(site, name);
        }
    }
}

// The cleaned value to store: known sites with acceptable names only, one each,
// in the page's order. `whyOut` names the first bad one, when there is one.
inline bool clean_player_socials(const std::string& text, std::string& cleanOut, std::string& whyOut)
{
    cleanOut.clear();
    whyOut.clear();
    std::size_t from = 0;
    while (from < text.size()) {
        std::size_t to = text.find(';', from);
        if (to == std::string::npos) {
            to = text.size();
        }
        const std::string piece = text.substr(from, to - from);
        from = to + 1;
        if (piece.empty()) {
            continue;
        }
        const std::size_t equals = piece.find('=');
        const std::string site = equals == std::string::npos ? piece : piece.substr(0, equals);
        const std::string name = equals == std::string::npos ? std::string() : piece.substr(equals + 1);
        if (!player_social_site_ok(site)) {
            whyOut = "That site is not one the launcher can link.";
            return false;
        }
        if (!player_social_name_ok(site, name)) {
            whyOut = "That doesn't look like a " + site + " account name.";
            return false;
        }
    }
    for (const char* const* at = player_social_sites(); *at != nullptr; ++at) {
        std::string found;
        each_player_social(text, [&](const std::string& site, const std::string& name) {
            if (site == *at && found.empty()) {
                found = name;
            }
        });
        if (!found.empty()) {
            cleanOut += std::string(*at) + "=" + found + ";";
        }
    }
    return true;
}

}  // namespace cs
