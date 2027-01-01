#pragma once

// ---------------------------------------------------------------------------
// The knives and gloves of a case, as the launcher knows them (30 Dec 2026).
//
//   * where csgo_gc's unusual_loot_lists.txt is on this PC. Beside our own
//     item list on the host and in the admin launcher, but in csgo_gc on a
//     player's PC, where the item list is the game's (csgo/scripts/items).
//     Looking only beside it left every player's card without knives and
//     gloves, and let every Covert into the preview of the Covert contract.
//   * which entry of a case stands for such a list, also when the file here is
//     missing or older than the item list: then the names are not known, but it
//     is still a case with golds, as it is for the host.
//   * the chance of one. The host's own table (GC/config.cpp, RarityWeights),
//     over the grades that are really in the case, as CaseOpening rolls it.
//     tools/run_case_contents_tests.sh compares the two tables.
//
// Header only, so nothing that builds tradeup.cpp needs another file.
// ---------------------------------------------------------------------------

#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

namespace cs {

/** csgo_gc's list of knives and gloves for this item list; "" when there is none. */
inline std::string read_rare_special_lists(const std::filesystem::path& itemsGame)
{
    const std::filesystem::path beside = itemsGame.parent_path();
    // <game>/csgo/scripts/items/items_game.txt -> <game>/csgo_gc
    const std::filesystem::path game = beside.parent_path().parent_path().parent_path();
    for (const std::filesystem::path& folder : {beside, game / "csgo_gc"}) {
        const std::filesystem::path file = folder / "unusual_loot_lists.txt";
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec)) {
            continue;
        }
        std::ifstream in(file, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        if (in && !text.str().empty()) {
            return text.str();
        }
    }
    return std::string();
}

/** "set_community_33_unusual", "unusual_revolving_list": a list of golds by its name. */
inline bool names_rare_special_list(std::string_view entry)
{
    constexpr std::string_view ending = "_unusual";
    return entry == "unusual_revolving_list" ||
           (entry.size() > ending.size() && entry.substr(entry.size() - ending.size()) == ending);
}

/** The host's weight for a grade; one it does not list (contraband) never drops. */
inline double case_grade_weight(int rarity)
{
    switch (rarity) {
    case 1: return 10000000.0;
    case 2: return 2000000.0;
    case 3: return 400000.0;
    case 4: return 80000.0;
    case 5: return 16000.0;
    case 6: return 3200.0;
    case 99: return 1280.0;
    default: return 0.0;
    }
}

/** The chance (0..1) that a case with golds and these other grades gives a gold. */
inline double rare_special_chance(const std::set<int>& otherGrades)
{
    double total = case_grade_weight(99);
    for (const int grade : otherGrades) {
        if (grade != 99) {
            total += case_grade_weight(grade);
        }
    }
    return case_grade_weight(99) / total;
}

}  // namespace cs
