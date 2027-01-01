// What a player gets at the end of a match. See match_drops.hpp.

#include "csgo_project/match_drops.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace cs {
namespace match_drops {

namespace {

constexpr int kCases = 0;
constexpr int kSouvenirs = 1;
constexpr int kCapsules = 2;
constexpr std::size_t kMaxItems = 15;       // up to 6 cases, 6 skins and 3 random
constexpr std::size_t kNameLength = 96;     // the plugins took names shorter than this
constexpr std::size_t kCollectionLength = 64;
constexpr float kGhostHuntSkinExponent = 1.0F;  // csgop_gh_skin_exponent

std::string trimmed(const std::string& text)
{
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; };
    std::size_t from = 0;
    std::size_t to = text.size();
    while (from < to && space(text[from])) ++from;
    while (to > from && space(text[to - 1])) --to;
    return text.substr(from, to - from);
}

std::string lower(std::string text)
{
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

bool contains(const std::string& lowerText, const char* lowerPart)
{
    return lowerText.find(lowerPart) != std::string::npos;
}

// Every line that is not empty and not a comment ("/" or "#" first).
std::vector<std::string> useful_lines(const std::string& text)
{
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (first && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
        first = false;
        line = trimmed(line);
        if (!line.empty() && line[0] != '/' && line[0] != '#') out.push_back(line);
    }
    return out;
}

std::vector<std::string> pieces(const std::string& line)
{
    std::vector<std::string> out;
    std::size_t from = 0;
    while (true) {
        const std::size_t tab = line.find('\t', from);
        out.push_back(trimmed(line.substr(from, tab == std::string::npos ? std::string::npos : tab - from)));
        if (tab == std::string::npos) return out;
        from = tab + 1;
    }
}

// Which kind of container a price sheet name is, -1 for none.
int classify(const std::string& name)
{
    if (name.find(" | ") != std::string::npos) return -1;  // "AK-47 | Case Hardened" is not a case
    const std::string low = lower(name);
    if (contains(low, "souvenir package")) return kSouvenirs;
    if (contains(low, "sticker capsule")) return contains(low, "autograph") ? -1 : kCapsules;
    if (!contains(low, "case")) return -1;
    for (const char* blocked : {"key", "capsule", "package", "pack", "pass", "sticker", "souvenir", "graffiti",
                                "patch", "music", "agent", "storage", "pin", "parcel", "gift"}) {
        if (contains(low, blocked)) return -1;
    }
    return kCases;
}

float weight_for(int cents, float exponent)
{
    return 1.0F / static_cast<float>(std::pow(static_cast<double>(cents), static_cast<double>(exponent)));
}

// The index of the game's crash file for the game that has just ended, or -1.
// The newest one wins when there are several; empty files never count.
std::size_t pick(const std::vector<float>& cumulative, float total, const Luck& luck)
{
    const float target = luck.unit() * total;
    std::size_t lo = 0;
    std::size_t hi = cumulative.size() - 1;
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (cumulative[mid] < target) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

std::string first_file(const std::string& folder, const char* name)
{
    if (folder.empty()) return std::string();
    std::ifstream in(std::filesystem::u8path(folder) / name, std::ios::binary);
    return in ? std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()) : std::string();
}

std::string built_in(const char* resource)
{
#ifdef _WIN32
    const HRSRC found = FindResourceA(nullptr, resource, reinterpret_cast<LPCSTR>(RT_RCDATA));
    const HGLOBAL loaded = found != nullptr ? LoadResource(nullptr, found) : nullptr;
    const void* bytes = loaded != nullptr ? LockResource(loaded) : nullptr;
    return bytes != nullptr ? std::string(static_cast<const char*>(bytes), SizeofResource(nullptr, found)) : std::string();
#else
    (void)resource;
    return std::string();
#endif
}

unsigned long long steam_id(const std::string& text)
{
    if (text.size() != 17 || text.find_first_not_of("0123456789") != std::string::npos) return 0;
    const unsigned long long id = std::strtoull(text.c_str(), nullptr, 10);
    return id > 76561197960265728ULL ? id : 0;
}

}  // namespace

int role_from_name(const std::string& name)
{
    return name == "supporter" ? kSupporterPlus : name == "donator" ? kSupporter : kPlayer;
}

const char* role_name(int role)
{
    return role == kSupporterPlus ? "supporter" : role == kSupporter ? "donator" : "player";
}

Luck real_luck()
{
    static thread_local std::mt19937_64 engine = [] {
        std::random_device device;
        std::seed_seq seed{device(), device(), device(), device(), device(), device(), device(), device()};
        return std::mt19937_64(seed);
    }();
    // 24 bits, so the float is exact and never rounds up to 1.
    return Luck{[] { return static_cast<float>(engine() >> 40) / 16777216.0F; },
                [] { return static_cast<unsigned int>(engine() >> 33); }};
}

bool Pools::load(const Files& files, std::string& problemOut)
{
    *this = Pools();
    fromFolder_ = files.fromFolder;
    const float exponents[3] = {static_cast<float>(std::atof(kDropCaseExponent)),
                                static_cast<float>(std::atof(kDropSouvenirExponent)),
                                static_cast<float>(std::atof(kDropCapsuleExponent))};
    std::vector<std::string> never;
    for (const std::string& line : useful_lines(files.exclusions)) {
        never.push_back(lower(line.substr(0, kNameLength - 1)));
    }
    if (never.empty()) {
        // It lists cases this game does not have, so without it players could
        // be given something they cannot use.
        problemOut = "drop_exclusions.cfg is missing or empty";
        return false;
    }
    const auto excluded = [&never](const std::string& name) {
        const std::string low = lower(name);
        return std::any_of(never.begin(), never.end(),
                           [&low](const std::string& part) { return low.find(part) != std::string::npos; });
    };

    for (const std::string& line : useful_lines(files.prices)) {
        const std::vector<std::string> parts = pieces(line);
        if (parts.size() < 2) continue;
        const std::string& name = parts[0];
        const int cents = std::atoi(parts[1].c_str());
        if (cents <= 0 || name.empty()) continue;
        prices_[name] = cents;
        const int pool = classify(name);
        if (pool == -1 || name.size() >= kNameLength || excluded(name)) continue;
        containers_[pool].total += weight_for(cents, exponents[pool]);
        containers_[pool].names.push_back(name);
        containers_[pool].cumulative.push_back(containers_[pool].total);
    }
    if (containers_[kCases].names.empty()) {
        problemOut = "price_sheet.tsv is missing or has no cases in it";
        return false;
    }

    std::unordered_set<std::string> collections;
    for (const std::string& line : useful_lines(files.collections)) collections.insert(line);
    std::unordered_set<std::string> finishes;
    for (const std::string& line : useful_lines(files.ghostHuntSkins)) finishes.insert(lower(line));
    std::unordered_set<std::string> ghostHuntHas;
    for (const std::string& line : useful_lines(files.skins)) {
        const std::vector<std::string> parts = pieces(line);
        if (parts.size() < 3) continue;
        Skin skin;
        skin.name = parts[0];
        skin.rarity = std::atoi(parts[1].c_str());
        skin.collection = parts[2];
        if (skin.rarity < 0 || skin.rarity > 5 || skin.name.size() >= kNameLength ||
            skin.collection.size() >= kCollectionLength || excluded(skin.name)) {
            continue;
        }
        if (collections.count(skin.collection) != 0) tiers_[skin.rarity].push_back(skin);

        const std::size_t bar = skin.name.find(" | ");
        if (bar == std::string::npos || finishes.count(lower(skin.name.substr(bar + 3))) == 0 ||
            !ghostHuntHas.insert(skin.name).second) {
            continue;
        }
        // Its usual price: the middle of its wears that have one.
        std::vector<int> prices;
        for (const char* wear : {"Factory New", "Minimal Wear", "Field-Tested", "Well-Worn", "Battle-Scarred"}) {
            const auto found = prices_.find(skin.name + " (" + wear + ")");
            if (found != prices_.end()) prices.push_back(found->second);
        }
        std::sort(prices.begin(), prices.end());
        constexpr int kGuess[6] = {5, 10, 30, 150, 800, 5000};
        const int cents = prices.empty() ? kGuess[skin.rarity] : prices[prices.size() / 2];
        skin.weight = weight_for(cents, kGhostHuntSkinExponent);
        ghostHuntTotal_ += skin.weight;
        ghostHunt_.push_back(skin);
    }
    std::istringstream weights(kDropSkinRarityWeights);
    for (int tier = 0; tier < 6; ++tier) {
        float weight = 0.0F;
        weights >> weight;
        if (!tiers_[tier].empty() && weight > 0.0F) tierTotal_ += weight;
        tierCumulative_[tier] = tierTotal_;
    }
    if (tierTotal_ <= 0.0F) {
        problemOut = "skin_collections.tsv or drop_collections.cfg is missing or has no skins in it";
        return false;
    }
    if (ghostHunt_.empty()) {
        problemOut = "ghosthunt_skins.txt is missing or has no skins in it";
        return false;
    }
    ready_ = true;
    return true;
}

bool Pools::add_container(int pool, std::vector<Drop>& out, const Luck& luck) const
{
    if (out.size() >= kMaxItems) return false;
    if (containers_[pool].names.empty()) pool = kCases;  // an empty pool falls back to a case
    if (containers_[pool].names.empty()) return false;
    Drop drop;
    drop.name = containers_[pool].names[pick(containers_[pool].cumulative, containers_[pool].total, luck)];
    drop.collection = "Cases";
    drop.type = kContainerType;
    drop.counted = true;
    out.push_back(drop);
    return true;
}

// Adds a skin to somebody's drops, never the same one twice.
bool Pools::add_skin(Kind kind, std::vector<Drop>& out, const Luck& luck) const
{
    if (out.size() >= kMaxItems) return false;
    const Skin* chosen = nullptr;
    if (kind == Kind::Match) {
        if (tierTotal_ <= 0.0F) return false;
        const float target = luck.unit() * tierTotal_;
        int tier = 0;
        while (tier < 5 && tierCumulative_[tier] < target) ++tier;
        if (tiers_[tier].empty()) return false;
        chosen = &tiers_[tier][luck.whole() % tiers_[tier].size()];
    } else {
        // Never the same skin twice for one player in one match, whatever the
        // wear, unless the whole list has been used.
        for (int repeats = 0; repeats < 2 && chosen == nullptr; ++repeats) {
            const auto has = [&out, repeats](const Skin& skin) {
                return repeats == 0 && std::any_of(out.begin(), out.end(), [&skin](const Drop& drop) {
                           return drop.type == kSkinType && drop.name == skin.name;
                       });
            };
            float left = 0.0F;
            for (const Skin& skin : ghostHunt_) {
                if (!has(skin)) left += skin.weight;
            }
            float target = luck.unit() * left;
            for (const Skin& skin : ghostHunt_) {
                if (has(skin)) continue;
                chosen = &skin;
                target -= skin.weight;
                if (target < 0.0F) break;
            }
        }
        if (chosen == nullptr) return false;
    }
    Drop drop;
    drop.name = chosen->name;
    drop.collection = chosen->collection;
    drop.type = kSkinType;
    drop.rarity = chosen->rarity;
    drop.wear = luck.unit();
    out.push_back(drop);
    return true;
}

// Rolls what one player gets after a match.
std::vector<Drop> Pools::roll(Kind kind, int role, bool win, const MemberPerks& perks, const Luck& luck) const
{
    std::vector<Drop> out;
    if (!ready_) return out;
    if (!perks.extraDrops) role = kPlayer;  // member drops are switched off
    const DropTable table = role == kSupporterPlus ? (win ? perks.plusWin : perks.plusLoss)
                            : role == kSupporter   ? (win ? perks.supporterWin : perks.supporterLoss)
                                                   : (win ? kPlayerWinDrops : kPlayerLossDrops);
    const auto between = [](int value, int most) { return std::max(0, std::min(value, most)); };
    // Cases, then the random slots, then skins: the daily limit trims from the end.
    for (int i = 0; i < between(table.cases, kMaxDropCases); ++i) {
        add_container(kCases, out, luck);
    }
    for (int i = 0; i < between(table.random, kMaxDropRandom); ++i) {
        if (role == kSupporterPlus && kind == Kind::Match) {
            const unsigned int which = luck.whole() % 3;
            add_container(which == 0 ? kCases : which == 1 ? kSouvenirs : kCapsules, out, luck);
        } else if (role != kPlayer) {
            // Ghost Hunt never gives a capsule (19 Dec 2026).
            add_container(luck.whole() % 2 == 0 ? kCases : kSouvenirs, out, luck);
        } else if (luck.whole() % 2 == 0 || !add_skin(kind, out, luck)) {
            add_container(kCases, out, luck);
        }
    }
    for (int i = 0; i < between(table.skins, kMaxDropSkins); ++i) {
        add_skin(kind, out, luck);
    }
    return out;
}

int Pools::price_cents(const Drop& drop) const
{
    const auto found = prices_.find(drop.type == kSkinType ? drop.name + " (" + wear_name(drop.wear) + ")" : drop.name);
    return found == prices_.end() ? 0 : found->second;
}

std::vector<std::pair<std::string, double>> Pools::ghost_hunt_chances() const
{
    std::vector<std::pair<std::string, double>> out;
    for (const Skin& skin : ghostHunt_) {
        out.emplace_back(skin.name, static_cast<double>(skin.weight) / static_cast<double>(ghostHuntTotal_));
    }
    return out;
}

std::string Pools::summary() const
{
    std::size_t skins = 0;
    for (const std::vector<Skin>& tier : tiers_) skins += tier.size();
    return std::to_string(containers_[kCases].names.size()) + " cases, " +
           std::to_string(containers_[kSouvenirs].names.size()) + " souvenir packages, " +
           std::to_string(containers_[kCapsules].names.size()) + " sticker capsules, " + std::to_string(skins) +
           " skins and " + std::to_string(ghostHunt_.size()) + " Ghost Hunt skins";
}

// Which lists are in use, and which CS2 cases can drop with them.
std::string Pools::lists_in_use() const
{
    std::string cases;
    for (const std::string& name : containers_[kCases].names) {
        for (const char* cs2 : {"Kilowatt", "Gallery", "Fever", "Genesis", "Dead Hand"}) {
            if (name.find(cs2) != std::string::npos) cases += (cases.empty() ? "" : ", ") + name;
        }
    }
    return (fromFolder_.empty() ? std::string("All drop lists are the ones built into the host.")
                                : "Drop lists read from the match_drops folder beside the host: " + fromFolder_ + ".") +
           " CS2 cases that can drop: " + (cases.empty() ? std::string("none") : cases) + ".";
}

int counted_drops(const std::vector<Drop>& drops)
{
    return static_cast<int>(std::count_if(drops.begin(), drops.end(), [](const Drop& drop) { return drop.counted; }));
}

std::vector<Drop> trim_to_allowed(const std::vector<Drop>& drops, int allowed)
{
    std::vector<Drop> out;
    int kept = 0;
    for (const Drop& drop : drops) {
        if (drop.counted && kept++ >= allowed) continue;
        out.push_back(drop);
    }
    return out;
}

const char* wear_name(float wear)
{
    return wear < 0.07F ? "Factory New" : wear < 0.15F ? "Minimal Wear" : wear < 0.38F ? "Field-Tested"
           : wear < 0.45F ? "Well-Worn" : "Battle-Scarred";
}

// Reads what the match server says about a finished match.
bool parse_report(const std::string& body, bool staff, Report& out, std::string& errorOut)
{
    out = Report();
    std::istringstream in(body);
    std::string line;
    std::string kind;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("P\t", 0) == 0) {
            const std::vector<std::string> parts = pieces(line);
            Earner player;
            player.steamId = parts.size() == 4 ? steam_id(parts[1]) : 0;
            if (player.steamId == 0 || (parts[2] != "win" && parts[2] != "loss") || parts[3].size() != 1 ||
                parts[3][0] < '0' || parts[3][0] > '2') {
                errorOut = "a player line could not be read";
                return false;
            }
            player.win = parts[2] == "win";
            player.role = parts[3][0] - '0';
            if (std::none_of(out.players.begin(), out.players.end(),
                             [&player](const Earner& other) { return other.steamId == player.steamId; })) {
                out.players.push_back(player);
            }
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        const std::string key = line.substr(0, equals);
        const std::string value = line.substr(equals + 1);
        if (key == "kind") kind = value;
        else if (key == "claim") out.claimKey = value;
        else if (key == "server") out.server = value.substr(0, 64);
        else if (key == "at") out.at = std::strtoll(value.c_str(), nullptr, 10);
        else if (key == "staff") out.staffId = steam_id(value);
    }
    const auto clean = [](const std::string& text) {
        return std::all_of(text.begin(), text.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ':' || c == '.' ||
                   c == '_' || c == '-';
        });
    };
    if (kind != "match" && kind != "ghosthunt") {
        errorOut = "the kind of match is missing";
        return false;
    }
    out.kind = kind == "ghosthunt" ? Kind::GhostHunt : Kind::Match;
    if (out.claimKey.empty() || out.claimKey.size() > 96 || !clean(out.claimKey) || !clean(out.server)) {
        errorOut = "the match reference is missing or not usable";
        return false;
    }
    // Staff drops are kept apart, so neither can ever stand in for the other.
    if (staff != (out.claimKey.rfind("staff:", 0) == 0)) {
        errorOut = "the match reference is of the wrong kind";
        return false;
    }
    if (staff && out.staffId == 0) {
        errorOut = "no staff member is named. Type the command in the game, not in the server console";
        return false;
    }
    if (out.players.empty() || out.players.size() > kMaxPlayers) {
        errorOut = "it names no players, or too many";
        return false;
    }
    return true;
}

std::string drops_to_text(const std::vector<Drop>& drops)
{
    std::string out;
    for (const Drop& drop : drops) {
        char numbers[64];
        std::snprintf(numbers, sizeof(numbers), "%d\t%d\t%.6f\t%d\t", drop.type, drop.rarity,
                      static_cast<double>(drop.wear), drop.counted ? 1 : 0);
        out += numbers + drop.name + "\t" + drop.collection + "\n";
    }
    return out;
}

std::vector<Drop> drops_from_text(const std::string& text)
{
    std::vector<Drop> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const std::vector<std::string> parts = pieces(line);
        if (parts.size() < 6) continue;
        Drop drop;
        drop.type = std::atoi(parts[0].c_str());
        drop.rarity = std::atoi(parts[1].c_str());
        drop.wear = static_cast<float>(std::atof(parts[2].c_str()));
        drop.counted = parts[3] == "1";
        drop.name = parts[4];
        drop.collection = parts[5];
        out.push_back(drop);
    }
    return out;
}

// The five files: a "match_drops" folder beside the host first, then the copies
// built into the program. False when any of them is in neither place.
bool read_files(const std::string& folder, Files& out, std::string& problemOut)
{
    const struct {
        const char* name;
        const char* resource;
        std::string& text;
    } wanted[] = {{"price_sheet.tsv", "MATCH_DROPS_PRICES", out.prices},
                  {"drop_exclusions.cfg", "MATCH_DROPS_EXCLUSIONS", out.exclusions},
                  {"skin_collections.tsv", "MATCH_DROPS_SKINS", out.skins},
                  {"drop_collections.cfg", "MATCH_DROPS_COLLECTIONS", out.collections},
                  {"ghosthunt_skins.txt", "MATCH_DROPS_GHOST_HUNT", out.ghostHuntSkins}};
    for (const auto& file : wanted) {
        file.text = first_file(folder, file.name);
        if (!file.text.empty()) out.fromFolder += (out.fromFolder.empty() ? "" : ", ") + std::string(file.name);
        if (file.text.empty()) file.text = built_in(file.resource);
        if (file.text.empty()) {
            problemOut = std::string(file.name) + " is missing";
            return false;
        }
    }
    return true;
}

}  // namespace match_drops
}  // namespace cs
