#pragma once

// Match drops, worked out by the host (23 Dec 2026).
//
// The game servers used to roll every player's drops themselves and give them
// through a staff account of their own. Now a game server only says who earned
// drops (who played enough, who won), and the host does the rest: it rolls the
// items here, counts the daily limit, and gives them
// (inventory_manager_match_drops.cpp). No game server holds an account.
//
// THE NUMBERS ARE THE PLUGINS' OWN, moved here unchanged:
//   normal matches  rewards_pools.sp and rewards_roll.sp
//   Ghost Hunt      ghosthunt/drops_pools.sp and drops_roll.sp
// The amounts per membership and the odds come from member_perks.hpp, which is
// what the game servers were already sent with every match. What can drop comes
// from five files built into the host program (host_data/match_drops). A file
// of the same name in a "match_drops" folder beside the host is used instead.
//
// This header has no database in it, so tools/match_drops_tests.cpp can compare
// it with the plugins' own code.

#include "csgo_project/member_perks.hpp"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace cs {
namespace match_drops {

enum class Kind { Match, GhostHunt };

// The website's old words: "donator" is Supporter, "supporter" is Supporter+.
enum Role { kPlayer = 0, kSupporter = 1, kSupporterPlus = 2 };

int role_from_name(const std::string& name);
const char* role_name(int role);

constexpr int kSkinType = 0;       // InventoryItemType::Skin
constexpr int kContainerType = 4;  // InventoryItemType::Case

struct Drop {
    std::string name;
    std::string collection;
    int type = kSkinType;
    int rarity = 0;
    float wear = 0.0F;
    bool counted = false;  // counts towards the daily limit (never a skin)
};

// Where the luck comes from: `unit` is 0 up to but not 1, `whole` is 0 or more.
struct Luck {
    std::function<float()> unit;
    std::function<unsigned int()> whole;
};
Luck real_luck();

struct Files {
    std::string prices;            // price_sheet.tsv
    std::string exclusions;        // drop_exclusions.cfg
    std::string skins;             // skin_collections.tsv
    std::string collections;       // drop_collections.cfg
    std::string ghostHuntSkins;    // ghosthunt_skins.txt
    std::string fromFolder;        // the names of those read from the folder, "" when all are built in
};

class Pools {
public:
    // False, with the reason, when something needed is missing or empty. Then
    // nothing may be rolled: the drops wait instead of being short.
    bool load(const Files& files, std::string& problemOut);
    bool ready() const { return ready_; }

    std::vector<Drop> roll(Kind kind, int role, bool win, const MemberPerks& perks, const Luck& luck) const;

    // What a drop is worth on the drops' own price sheet, 0 when not known.
    int price_cents(const Drop& drop) const;
    // The chance of each Ghost Hunt skin, for sm_gh_drops_check.
    std::vector<std::pair<std::string, double>> ghost_hunt_chances() const;
    std::string summary() const;
    // Which lists are in use, and which CS2 cases can drop with them.
    std::string lists_in_use() const;

private:
    struct Weighted {
        std::vector<std::string> names;
        std::vector<float> cumulative;
        float total = 0.0F;
    };
    struct Skin {
        std::string name;
        std::string collection;
        int rarity = 0;
        float weight = 0.0F;
    };
    bool add_container(int pool, std::vector<Drop>& out, const Luck& luck) const;
    bool add_skin(Kind kind, std::vector<Drop>& out, const Luck& luck) const;

    bool ready_ = false;
    Weighted containers_[3];           // cases, souvenir packages, sticker capsules
    std::vector<Skin> tiers_[6];       // normal matches: by rarity
    float tierCumulative_[6] = {};
    float tierTotal_ = 0.0F;
    std::vector<Skin> ghostHunt_;      // Ghost Hunt: its own list
    float ghostHuntTotal_ = 0.0F;
    std::unordered_map<std::string, int> prices_;
    std::string fromFolder_;
};

int counted_drops(const std::vector<Drop>& drops);
// Keeps the first `allowed` counted drops. Skins always stay.
std::vector<Drop> trim_to_allowed(const std::vector<Drop>& drops, int allowed);

const char* wear_name(float wear);

// What a game server sends to POST /v1/drops/match and /v1/drops/staff.
struct Earner {
    unsigned long long steamId = 0;
    bool win = false;
    int role = kPlayer;  // the role the game server knows (its look-up and its hand-made lists)
};
struct Report {
    Kind kind = Kind::Match;
    std::string claimKey;  // the same on every resend; one per match and map
    std::string server;
    long long at = 0;      // when the match ended
    unsigned long long staffId = 0;  // who typed the command (staff drops only)
    std::vector<Earner> players;
};
constexpr std::size_t kMaxPlayers = 64;
bool parse_report(const std::string& body, bool staff, Report& out, std::string& errorOut);

// The items as they are kept in the database, one line each.
std::string drops_to_text(const std::vector<Drop>& drops);
std::vector<Drop> drops_from_text(const std::string& text);

// The five files: a "match_drops" folder beside the host first, then the copies
// built into the program. False when any of them is in neither place.
bool read_files(const std::string& folder, Files& out, std::string& problemOut);

}  // namespace match_drops
}  // namespace cs
