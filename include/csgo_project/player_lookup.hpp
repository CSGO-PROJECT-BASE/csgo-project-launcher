#pragma once

// ---------------------------------------------------------------------------
//
// A moderator types part of a name and the box offers the players it could be,
// on every key. Asking the database each time would read the whole players
// table per key (a name is looked for anywhere inside it, which no index
// helps), so the host keeps the names in memory, reads them again now and
// then, and searches them here.
//
// Nothing in this file touches the database or the network: the inventory
// repository fills it (load_player_lookup) and the tests fill it by hand.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cs {

struct PlayerLookupEntry {
    unsigned long long steamId = 0;
    /** The name shown everywhere: the one they chose, or else their Steam name. */
    std::string name;
    std::string steamName;
    /** Names they used before, newest first. */
    std::vector<std::string> earlier;
    std::string discord;
    unsigned long long discordId = 0;
    long long lastSeenAt = 0;
    long long createdAt = 0;
};

struct PlayerLookupHit {
    PlayerLookupEntry player;
    /** What the typed words were found in: "name", "steam", "earlier", "discord" or "id". */
    std::string matched;
    /** How many OTHER players go by this player's shown name right now. */
    int sameName = 0;
    bool banned = false;
};

/**
 * A name made plain for comparing: small letters, and the common accents taken
 * off, so "José" is found by "jose". Covers Latin, Greek and Cyrillic, which is
 * what our names are written in; anything else is compared as it is.
 */
inline std::string fold_player_name(const std::string& text)
{
    static const char* const kLatin1[64] = {
        "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",
        "d", "n", "o", "o", "o", "o", "o", nullptr, "o", "u", "u", "u", "u", "y", "th", "ss",
        "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",
        "d", "n", "o", "o", "o", "o", "o", nullptr, "o", "u", "u", "u", "u", "y", "th", "y"};
    // U+0100 to U+017F, one plain letter each ('*' keeps the character).
    static const char kLatinA[] =
        "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiii**jjkkkllllllllll"
        "nnnnnnnnnoooooo**rrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    std::string out;
    out.reserve(text.size());
    const auto put = [&out](std::uint32_t code) {
        if (code < 0x80) {
            out.push_back(static_cast<char>(code));
        } else if (code < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    };
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char first = static_cast<unsigned char>(text[i]);
        if (first < 0x80) {
            out.push_back(first >= 'A' && first <= 'Z' ? static_cast<char>(first + 32) : static_cast<char>(first));
            ++i;
            continue;
        }
        const bool two = first >= 0xC2 && first <= 0xDF && i + 1 < text.size()
            && (static_cast<unsigned char>(text[i + 1]) & 0xC0) == 0x80;
        if (!two) {
            out.push_back(text[i++]);
            continue;
        }
        std::uint32_t code = ((first & 0x1FU) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3FU);
        i += 2;
        if (code >= 0xC0 && code <= 0xFF && kLatin1[code - 0xC0] != nullptr) {
            out += kLatin1[code - 0xC0];
            continue;
        }
        if (code >= 0x100 && code < 0x100 + sizeof(kLatinA) - 1 && kLatinA[code - 0x100] != '*') {
            out.push_back(kLatinA[code - 0x100]);
            continue;
        }
        if ((code >= 0x391 && code <= 0x3A9) || (code >= 0x410 && code <= 0x42F)) {
            code += 0x20;
        } else if (code >= 0x400 && code <= 0x40F) {
            code += 0x50;
        }
        put(code);
    }
    return out;
}

class PlayerLookup {
public:
    void replace(std::vector<PlayerLookupEntry> players)
    {
        rows_.clear();
        sameName_.clear();
        rows_.reserve(players.size());
        for (auto& player : players) {
            Row row;
            row.name = fold_player_name(player.name);
            row.steam = fold_player_name(player.steamName);
            row.discord = fold_player_name(player.discord);
            row.id = std::to_string(player.steamId);
            for (const auto& old : player.earlier) {
                row.earlier.push_back(fold_player_name(old));
            }
            row.player = std::move(player);
            rows_.push_back(std::move(row));
        }
        for (const auto& row : rows_) {
            if (!row.name.empty()) {
                ++sameName_[row.name];
            }
            if (!row.steam.empty() && row.steam != row.name) {
                ++sameName_[row.steam];
            }
        }
    }

    std::size_t size() const { return rows_.size(); }

    /**
     * The players the typed text could mean, best first, at most `limit`.
     * `moreOut` says some were left out, so the box can ask for another letter
     * instead of looking complete.
     *
     * Order: the exact Steam ID, then the exact name, then a name that starts
     * with it, then a name that holds it; the shown name before the Steam name,
     * before an earlier name, before Discord. Equal ones: the player seen most
     * lately first, and then by Steam ID, so the order never jumps about.
     */
    std::vector<PlayerLookupHit> search(const std::string& typed, std::size_t limit, bool& moreOut) const
    {
        moreOut = false;
        std::vector<PlayerLookupHit> hits;
        const std::string wanted = trimmed(fold_player_name(typed));
        if (wanted.empty() || limit == 0) {
            return hits;
        }
        const bool digits = wanted.size() >= 4 && wanted.find_first_not_of("0123456789") == std::string::npos;

        struct Found {
            int rank;
            const Row* row;
            const char* matched;
        };
        std::vector<Found> found;
        for (const auto& row : rows_) {
            int best = 1000;
            const char* where = "";
            const auto consider = [&best, &where](int rank, const char* what) {
                if (rank < best) {
                    best = rank;
                    where = what;
                }
            };
            if (digits) {
                if (row.id == wanted || (row.player.discordId != 0 && std::to_string(row.player.discordId) == wanted)) {
                    consider(0, row.id == wanted ? "id" : "discord");
                } else if (row.id.find(wanted) != std::string::npos) {
                    consider(60, "id");
                }
            }
            consider(rank_of(row.name, wanted, 10), "name");
            consider(rank_of(row.steam, wanted, 11), "steam");
            for (const auto& old : row.earlier) {
                consider(rank_of(old, wanted, 12), "earlier");
            }
            consider(rank_of(row.discord, wanted, 13), "discord");
            if (best < 1000) {
                found.push_back({best, &row, where});
            }
        }
        const auto before = [](const Found& a, const Found& b) {
            if (a.rank != b.rank) {
                return a.rank < b.rank;
            }
            if (a.row->player.lastSeenAt != b.row->player.lastSeenAt) {
                return a.row->player.lastSeenAt > b.row->player.lastSeenAt;
            }
            return a.row->player.steamId < b.row->player.steamId;
        };
        const std::size_t count = std::min(limit, found.size());
        std::partial_sort(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(count), found.end(), before);
        moreOut = found.size() > count;
        hits.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            PlayerLookupHit hit;
            hit.player = found[i].row->player;
            hit.matched = found[i].matched;
            const auto same = sameName_.find(found[i].row->name);
            hit.sameName = same == sameName_.end() ? 0 : std::max(0, same->second - 1);
            hits.push_back(std::move(hit));
        }
        return hits;
    }

private:
    struct Row {
        PlayerLookupEntry player;
        std::string name;
        std::string steam;
        std::string discord;
        std::string id;
        std::vector<std::string> earlier;
    };

    static std::string trimmed(const std::string& text)
    {
        const std::size_t from = text.find_first_not_of(" \t\r\n");
        if (from == std::string::npos) {
            return std::string();
        }
        return text.substr(from, text.find_last_not_of(" \t\r\n") - from + 1);
    }

    /** 1000 when `text` does not hold `wanted`. Exact 10s, starts with 20s, holds it 40s. */
    static int rank_of(const std::string& text, const std::string& wanted, int exact)
    {
        const std::size_t at = text.find(wanted);
        if (at == std::string::npos) {
            return 1000;
        }
        if (text.size() == wanted.size()) {
            return exact;
        }
        return at == 0 ? exact + 10 : exact + 30;
    }

    std::vector<Row> rows_;
    std::unordered_map<std::string, int> sameName_;
};

/**
 * The old name in a paid name change's ledger note, "Name change: old -> new"
 * (buy_display_name_change). Empty when the note is not one.
 */
inline std::string earlier_name_from_note(const std::string& note)
{
    static const std::string start = "Name change: ";
    if (note.compare(0, start.size(), start) != 0) {
        return std::string();
    }
    const std::size_t arrow = note.find(" -> ", start.size());
    return arrow == std::string::npos ? std::string() : note.substr(start.size(), arrow - start.size());
}

}  // namespace cs
