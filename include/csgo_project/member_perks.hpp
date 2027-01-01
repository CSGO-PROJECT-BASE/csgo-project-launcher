#pragma once

// Member perks (7 Oct 2026): what a Supporter or Supporter+ membership gives,
// as one small set of settings the owners change from the admin launcher
// (Admin, Donator perks) instead of from files on the game servers.
//
// "Donator" is what the two memberships were called until 5 Oct 2026, and the
// website and the game server plugin still use the old words underneath:
// their "donator" is a Supporter and their "supporter" is a Supporter+.
//
// The settings are kept on the host (host_settings.member_perks) and reach
// the three places that give a perk:
//
//   * the launcher asks the host who may make highlight clips and whose name
//     is coloured (GET /v1/stats/perks, answered in host_runtime.cpp);
//   * the game servers are told the end of match drops in each match's
//     config (the "cvars" block, see MatchmakingService), so nothing has to
//     be typed on a server.
//
// Everything here is plain text handling with no Windows in it, so the host,
// the launcher and the tests all use the same code.

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <string>

namespace cs {

// End of match drops for one result: guaranteed cases, skins, and "random"
// slots (a Supporter's random slot is a case or a souvenir package; a
// Supporter+'s is a case, a souvenir package or a sticker capsule).
struct DropTable {
    int cases = 0;
    int skins = 0;
    int random = 0;
};

// The most the game server plugin accepts of each (rewards.sp, GetRewardTable).
constexpr int kMaxDropCases = 6;
constexpr int kMaxDropSkins = 6;  // 4 Nov 2026: was 4 takes 6)
constexpr int kMaxDropRandom = 3;

struct MemberPerks {
    // Who may make highlight clips: "members" (Supporter, Supporter+ and
    // staff), "daily" (members and staff as many as they like, everyone else
    // freeClipsPerDay a UK day, 19 Nov 2026), "everyone", or "off" (nobody,
    // and the buttons are not shown).
    std::string clips = "daily";
    // 19 Nov 2026, free and paid limits. How many clips a player without a
    // membership may make each UK day while clips is "daily".
    int freeClipsPerDay = 1;
    // The 2D replay: when locked, players without a membership can only
    // watch the replay of matches that ended in the last freeReplayHours
    // (0: no replays at all). Members and staff watch every match.
    bool lockReplay = true;
    int freeReplayHours = 24;
    // The Stats page: when locked, players without a membership see the
    // Overview and Matches tabs; the deeper tabs are for members.
    bool lockStats = true;
    // The after-match coach: when locked, players without a membership see
    // the verdict and the one focus for next match; the rest is for members.
    bool lockCoach = true;
    // Whether members' names are shown in their membership's colour.
    bool nameColours = true;
    // Whether members get their own end of match drops. Off means a member
    // gets exactly what a player without a membership gets.
    bool extraDrops = true;
    // 4 Nov 2026: about five times the value they were (was 2 2 1 / 1 2 1
    // and 3 3 1 / 2 2 1), together with the better odds in
    // member_perks_match_cvars below.
    DropTable supporterWin{3, 4, 2};
    DropTable supporterLoss{3, 4, 1};
    DropTable plusWin{4, 6, 2};
    DropTable plusLoss{3, 4, 2};
    // 25 Oct 2026: members lose less when they sell. The auction house tax a
    // Supporter and a Supporter+ pays on a sale (everyone else pays the
    // house's auction_tax_percent, 15 by default) -- never more than that --
    // and the percentage points added to a member's quick sell rate.
    int auctionTaxSupporter = 10;
    int auctionTaxPlus = 5;
    int quickSellBonusSupporter = 3;
    int quickSellBonusPlus = 6;
};

constexpr int kMaxMemberAuctionTax = 50;
constexpr int kMaxMemberQuickSellBonus = 30;

// What a member pays and gets when selling (25 Oct 2026). tier: 0 none,
// 1 Supporter, 2 Supporter+. The house tax is what everybody else pays; a
// member never pays more than it.
inline int member_auction_tax_percent(const MemberPerks& perks, int tier, int houseTaxPercent)
{
    if (tier == 2) {
        return std::min(houseTaxPercent, perks.auctionTaxPlus);
    }
    if (tier == 1) {
        return std::min(houseTaxPercent, perks.auctionTaxSupporter);
    }
    return houseTaxPercent;
}

inline int member_quick_sell_bonus(const MemberPerks& perks, int tier)
{
    return tier == 2 ? perks.quickSellBonusPlus : tier == 1 ? perks.quickSellBonusSupporter : 0;
}

inline bool member_perks_clips_mode_ok(const std::string& mode)
{
    return mode == "members" || mode == "daily" || mode == "everyone" || mode == "off";
}

constexpr int kMaxFreeClipsPerDay = 20;
constexpr int kMaxFreeReplayHours = 24 * 30;

// How many clips an account may make each UK day under these settings
// (19 Nov 2026): -1 as many as they like, 0 none.
inline int member_perks_clip_limit(const MemberPerks& perks, bool staff, bool member)
{
    if (perks.clips == "off") {
        return 0;
    }
    if (perks.clips == "everyone" || staff || member) {
        return -1;
    }
    return perks.clips == "daily" ? perks.freeClipsPerDay : 0;
}

// Whether an account may make clips under these settings.
inline bool member_perks_may_clip(const MemberPerks& perks, bool staff, bool member)
{
    // "daily" lets everyone start one; the count is checked separately
    // (member_perks_clip_limit).
    if (perks.clips == "off") {
        return false;
    }
    return perks.clips == "everyone" || perks.clips == "daily" || staff || member;
}

// Whether every count is one the plugin accepts.
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline bool drops_ok(const DropTable& table)
{
    return table.cases >= 0 && table.cases <= kMaxDropCases && table.skins >= 0 && table.skins <= kMaxDropSkins &&
           table.random >= 0 && table.random <= kMaxDropRandom;
}

// "2 2 1": the way the plugin's cvars take a table.
inline std::string drop_table_text(const DropTable& table)
{
    return std::to_string(table.cases) + " " + std::to_string(table.skins) + " " + std::to_string(table.random);
}

// Reads "cases skins random". False, leaving `out` alone, unless it is three
// whole numbers within what the plugin accepts.
inline bool parse_drop_table(const std::string& text, DropTable& out)
{
    std::istringstream in(text);
    std::string parts[3];
    std::string extra;
    if (!(in >> parts[0] >> parts[1] >> parts[2]) || (in >> extra)) {
        return false;
    }
    int values[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        if (parts[i].empty() || parts[i].size() > 2 ||
            parts[i].find_first_not_of("0123456789") != std::string::npos) {
            return false;
        }
        values[i] = std::atoi(parts[i].c_str());
    }
    if (values[0] > kMaxDropCases || values[1] > kMaxDropSkins || values[2] > kMaxDropRandom) {
        return false;
    }
    out.cases = values[0];
    out.skins = values[1];
    out.random = values[2];
    return true;
}

// 4 Nov 2026: written with the settings from today on. Settings saved
// before it carry the old, smaller drop tables, so when this mark is
// missing the four drop tables are read as the new defaults instead. The
// next save from Admin, Donator perks writes the mark, and from then on the
// owners' own numbers stand.
constexpr const char* kDropsBoostMark = "20261104";

// 19 Nov 2026: written with the settings from today on, like the mark above.
// Settings saved before the free and paid limits have clips on "everyone"
// (set on 2 Nov while there was no way to pay). When this mark is missing,
// "everyone" is read as "daily", so the 1 a day limit is on from the first
// start of the new host with nothing to switch. The owners can still pick
// "everyone" again in Admin, Donator perks, and that save writes the mark.
constexpr const char* kLimitsMark = "20261119";

// One setting by its short name, as it is stored and sent. False when the
// name is not one of ours or the value is not acceptable; `perks` is then
// left as it was.
inline bool member_perks_set(MemberPerks& perks, const std::string& key, const std::string& value)
{
    if (key == "clips") {
        if (!member_perks_clips_mode_ok(value)) {
            return false;
        }
        perks.clips = value;
        return true;
    }
    if (key == "colours" || key == "drops") {
        if (value != "0" && value != "1") {
            return false;
        }
        (key == "colours" ? perks.nameColours : perks.extraDrops) = value == "1";
        return true;
    }
    if (key == "taxSupporter" || key == "taxPlus" || key == "quickSupporter" || key == "quickPlus") {
        if (value.empty() || value.size() > 3 || value.find_first_not_of("0123456789") != std::string::npos) {
            return false;
        }
        const int number = std::atoi(value.c_str());
        const bool tax = key == "taxSupporter" || key == "taxPlus";
        if (number > (tax ? kMaxMemberAuctionTax : kMaxMemberQuickSellBonus)) {
            return false;
        }
        (key == "taxSupporter"     ? perks.auctionTaxSupporter
         : key == "taxPlus"        ? perks.auctionTaxPlus
         : key == "quickSupporter" ? perks.quickSellBonusSupporter
                                   : perks.quickSellBonusPlus) = number;
        return true;
    }
    if (key == "dropsBoost") {
        return value == kDropsBoostMark;  // the mark itself (see kDropsBoostMark)
    }
    if (key == "limits") {
        return value == kLimitsMark;  // the mark itself (see kLimitsMark)
    }
    if (key == "lockReplay" || key == "lockStats" || key == "lockCoach") {
        if (value != "0" && value != "1") {
            return false;
        }
        (key == "lockReplay" ? perks.lockReplay : key == "lockStats" ? perks.lockStats : perks.lockCoach) =
            value == "1";
        return true;
    }
    if (key == "freeClips" || key == "replayHours") {
        if (value.empty() || value.size() > 4 || value.find_first_not_of("0123456789") != std::string::npos) {
            return false;
        }
        const int number = std::atoi(value.c_str());
        if (number > (key == "freeClips" ? kMaxFreeClipsPerDay : kMaxFreeReplayHours)) {
            return false;
        }
        (key == "freeClips" ? perks.freeClipsPerDay : perks.freeReplayHours) = number;
        return true;
    }
    if (key == "supporterWin") {
        return parse_drop_table(value, perks.supporterWin);
    }
    if (key == "supporterLoss") {
        return parse_drop_table(value, perks.supporterLoss);
    }
    if (key == "plusWin") {
        return parse_drop_table(value, perks.plusWin);
    }
    if (key == "plusLoss") {
        return parse_drop_table(value, perks.plusLoss);
    }
    return false;
}

// The settings as "name=value" pieces with `separator` after each one: a
// line break for sending, ';' for the one database column.
inline std::string member_perks_text(const MemberPerks& perks, char separator)
{
    std::string out;
    const auto add = [&out, separator](const char* key, const std::string& value) {
        out += key;
        out += '=';
        out += value;
        out += separator;
    };
    add("clips", perks.clips);
    add("colours", perks.nameColours ? "1" : "0");
    add("drops", perks.extraDrops ? "1" : "0");
    add("supporterWin", drop_table_text(perks.supporterWin));
    add("supporterLoss", drop_table_text(perks.supporterLoss));
    add("plusWin", drop_table_text(perks.plusWin));
    add("plusLoss", drop_table_text(perks.plusLoss));
    add("taxSupporter", std::to_string(perks.auctionTaxSupporter));
    add("taxPlus", std::to_string(perks.auctionTaxPlus));
    add("quickSupporter", std::to_string(perks.quickSellBonusSupporter));
    add("quickPlus", std::to_string(perks.quickSellBonusPlus));
    add("dropsBoost", kDropsBoostMark);
    add("freeClips", std::to_string(perks.freeClipsPerDay));
    add("lockReplay", perks.lockReplay ? "1" : "0");
    add("replayHours", std::to_string(perks.freeReplayHours));
    add("lockStats", perks.lockStats ? "1" : "0");
    add("lockCoach", perks.lockCoach ? "1" : "0");
    add("limits", kLimitsMark);
    return out;
}

// Reads what member_perks_text wrote. Anything missing or not acceptable
// keeps its default, so an empty or damaged value is simply the defaults.
inline MemberPerks member_perks_from_text(const std::string& text, char separator)
{
    MemberPerks perks;
    bool boosted = false;
    bool limitsMarked = false;
    std::size_t from = 0;
    while (from < text.size()) {
        std::size_t to = text.find(separator, from);
        if (to == std::string::npos) {
            to = text.size();
        }
        std::string piece = text.substr(from, to - from);
        from = to + 1;
        while (!piece.empty() && (piece.back() == '\r' || piece.back() == ' ')) {
            piece.pop_back();
        }
        const std::size_t equals = piece.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        if (piece.substr(0, equals) == "dropsBoost" && piece.substr(equals + 1) == kDropsBoostMark) {
            boosted = true;
        }
        if (piece.substr(0, equals) == "limits" && piece.substr(equals + 1) == kLimitsMark) {
            limitsMarked = true;
        }
        member_perks_set(perks, piece.substr(0, equals), piece.substr(equals + 1));
    }
    if (!boosted) {
        const MemberPerks fresh;
        perks.supporterWin = fresh.supporterWin;
        perks.supporterLoss = fresh.supporterLoss;
        perks.plusWin = fresh.plusWin;
        perks.plusLoss = fresh.plusLoss;
    }
    if (!limitsMarked && perks.clips == "everyone") {
        perks.clips = "daily";
    }
    return perks;
}

// What a player without a membership gets, the odds, and the daily limit
// (4 Nov 2026). Not owner settings: change them here. The odds: a container
// is weighted 1 / price^exponent (lower = dearer ones more often); the skin
// weights are grey, light blue, blue, purple, pink, red.
constexpr DropTable kPlayerWinDrops{2, 2, 3};   // was 1 1 2
constexpr DropTable kPlayerLossDrops{2, 2, 1};  // was 1 1 1
constexpr const char* kDropCaseExponent = "0.2";        // was 0.42
constexpr const char* kDropSouvenirExponent = "0.35";   // was 0.48
constexpr const char* kDropCapsuleExponent = "0.2";     // was 0.38
constexpr const char* kDropSkinRarityWeights = "60 20 12 5 2 0.2";  // was 84 10 5 1 0.5 0.001
constexpr const char* kDropsDailyLimit = "40";          // was 20

// The lines that go in a match config's "cvars" block so the game server
// gives these drops (two spaces deeper than the block, like its other lines).
inline std::string member_perks_match_cvars(const MemberPerks& perks)
{
    std::string out;
    const auto add = [&out](const char* name, const std::string& value) {
        out += "    \"";
        out += name;
        out += "\" \"";
        out += value;
        out += "\"\n";
    };
    add("csgop_rewards_member_extras", perks.extraDrops ? "1" : "0");
    // 4 Nov 2026: what everybody gets, the odds and the daily limit, sent with
    // every match too. SourceMod writes a server's cfg file only once, so a
    // new plugin default never reaches a server that already has one; this
    // way the servers always use these, whatever their cfg files say.
    add("csgop_rewards_player_win", drop_table_text(kPlayerWinDrops));
    add("csgop_rewards_player_loss", drop_table_text(kPlayerLossDrops));
    add("csgop_rewards_case_exponent", kDropCaseExponent);
    add("csgop_rewards_souvenir_exponent", kDropSouvenirExponent);
    add("csgop_rewards_capsule_exponent", kDropCapsuleExponent);
    add("csgop_rewards_skin_rarity_weights", kDropSkinRarityWeights);
    add("csgop_drops_daily_limit", kDropsDailyLimit);
    add("csgop_rewards_donator_win", drop_table_text(perks.supporterWin));
    add("csgop_rewards_donator_loss", drop_table_text(perks.supporterLoss));
    add("csgop_rewards_supporter_win", drop_table_text(perks.plusWin));
    add("csgop_rewards_supporter_loss", drop_table_text(perks.plusLoss));
    return out;
}

}  // namespace cs
