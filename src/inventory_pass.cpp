// ---------------------------------------------------------------------------
// THE SEASON PASS, BOTH ENDS (6 Nov 2026).
//
// The rules live in season_pass.hpp, the shared formats in
// the pass link rules. This file is
//
//   - the launcher's request (pass_request), as the signed-in player, through
//     the channel the game's GC requests take: the host checks the identity
//     token first, exactly as it does for missions. On the host itself
//     (HostDatabase) the request goes straight into handle_service_request
//     with the host's own token lines, the way mint_request does it;
//   - the HOST HALF (pass_action_locked), which answers four actions:
//
//       pass_state       the player's pass: season, Stars earned and
//                        spendable, the lap and its claimed tiers, the six
//                        cases rolled for it (names and def indexes)
//       pass_claim       the launcher page claims one tier
//       mint_pass_claim  the game's pass page claims one tier (through the
//                        mint bridge, so inside the mint block: the token,
//                        the mint library and the schema handshake apply)
//       mint_op_redeem   the game's Armory spends Stars on one item
//
// THE HOST IS THE ONE SOURCE OF TRUTH. The launcher page and the game's pages
// draw what pass_state says. Every grant and every spend is one transaction
// in the repository (grant_pass_tier, redeem_armory), and a tier is given
// once because pass_claims' PRIMARY KEY says so -- whichever page asked, and
// however often.
//
// ACCESS. Live for a player when host_settings.season_pass_everyone is on,
// or the player is on admin_whitelist ("admins first, then an admin switch
// turns it on for everyone"). Not live: pass_state answers ok=1 live=0 and
// nothing else; a claim or a spend is refused with
// kSeasonPassNotLiveForYou.
//
// STARS (repository: star_totals). earned = kStarsPerMatch x the player's
// elo_history rows in the season (disconnected = 0), counted and never
// written, + star_ledger's earned_delta (missions, admins). balance = earned
// + star_ledger's balance_delta (+5 tiers, Armory spends, admins). The pass
// runs on earned, the Armory on the balance, so spending never moves anybody
// back down the track and the +5 tiers never move anybody up it.
//
// A LAP'S CASES are rolled once, when the lap is first needed --
// price_bands(the host's priced CS:GO-era weapon cases, built exactly as
// bridge_commands' pass/state preview builds them) then roll_lap_cases(
// lap_seed(steam, season, lap)) -- and stored in pass_laps, so a price-sheet
// change never changes a lap somebody has already seen.
//
// WHAT A TIER GIVES (tier_rule): a case stack is caseCount x the lap's case
// for the slot, each through MintService::purchase(def); +5 Stars is a
// balance-only ledger row; a Collection Drop is one roll of a random Armory
// collection (season 10's selfopeningitem_cs2ports_col_* entries), a
// Classified / Covert drop one skin of that shown rarity from a random
// collection holding one (csgo_gc's GcMint::Engine::PassCollectionDrop).
// Crate origin, the normal quality rules, never StatTrak. Item uids are
// derived (season_pass::grant_item_uid), so a grant run twice names the
// same rows.
//
// AUTO-CLAIM. Whenever pass_state or a claim runs, every unclaimed tier of
// every lap before the current one is given first, marked auto = 1. At most
// kAutoClaimGrantsPerRequest tiers per request, so a player many laps behind
// (an admin's large earned grant) cannot hold the host's lock for minutes:
// the rest follow on the next request, and the launcher asks every minute
// while the game runs.
// ---------------------------------------------------------------------------

#include "csgo_project/inventory_manager.hpp"

#include "csgo_project/season_pass.hpp"
#include "csgo_project/item_limits.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/mint_service.hpp"
#include "csgo_project/season.hpp"
#include "csgo_project/season_rewards.hpp"

#ifdef CS_ADMIN_BUILD
// The same seven arrays, in the same order, as client_state.hpp's
// all_catalog_entries() -- the list the pass page's preview rolls from.
#include "item_catalog.hpp"
#include "base_item_catalog.hpp"
#include "collectible_catalog.hpp"
#include "doppler_phase_catalog.hpp"
#include "music_kit_catalog.hpp"
#endif

#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <map>
#include <mutex>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace cs {

namespace {

// The service's line protocol (key=value, one a line), in this file's own
// copy the way inventory_progression.cpp keeps one: the ones in
// inventory_manager.cpp are private to that file.

/** A value on one line: tabs and newlines become spaces. Empty stays empty. */
std::string pass_plain(std::string value)
{
    for (char& c : value) {
        if (c == '\t' || c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return value;
}

/** The service's refusal, as error_response writes it (an empty message is "<empty>"). */
std::string pass_refuse(const std::string& message)
{
    const std::string text = pass_plain(message);
    return "ok=0\nerror=" + (text.empty() ? std::string("<empty>") : text) + "\n";
}

#ifdef CS_ADMIN_BUILD

std::string pass_value(const std::vector<std::string>& lines, const std::string& key)
{
    const std::string prefix = key + "=";
    for (const std::string& line : lines) {
        if (line.rfind(prefix, 0) == 0) {
            return line.substr(prefix.size());
        }
    }
    return std::string();
}

std::vector<std::string> pass_split_lines(const std::string& text)
{
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
}

namespace pass = season_pass;

// The in-game operation's slot: the Armory's entries and the collections the
// drops roll from are season 10's operational_point_redeemable list in the
// host's items_game.txt. A different number from the launcher season the
// Stars belong to (PASS_LINK_SPEC.md section 1).
constexpr std::uint32_t kArmorySeason = 10;

// See AUTO-CLAIM above.
constexpr int kAutoClaimGrantsPerRequest = 40;

/** Every catalog entry, in all_catalog_entries() order. */
template <typename Visit>
void for_each_catalog_entry(Visit&& visit)
{
    for (const ItemCatalogEntry& entry : ITEM_CATALOG) visit(entry);
    for (const ItemCatalogEntry& entry : EXTRA_ITEM_CATALOG) visit(entry);
    for (const ItemCatalogEntry& entry : MISSING_SKINS_CATALOG) visit(entry);
    for (const ItemCatalogEntry& entry : DOPPLER_PHASE_CATALOG) visit(entry);
    for (const ItemCatalogEntry& entry : COLLECTIBLE_CATALOG) visit(entry);
    for (const ItemCatalogEntry& entry : MUSIC_KIT_CATALOG) visit(entry);
    for (const ItemCatalogEntry& entry : BASE_ITEM_CATALOG) visit(entry);
}

/**
 * The cases a lap is rolled from: every CS:GO-era weapon case the catalog
 * holds that the price sheet values, first of each name. EXACTLY the list
 * bridge_commands' pass/state preview builds (collection "Cases",
 * is_weapon_case_name, is_csgo_era_container, sheet price > 0, de-duplicated
 * by name), so the preview an admin judged is the pass the host gives.
 */
std::vector<pass::PricedCase> pass_priced_cases(const InventoryManager::SheetPriceLookup& price, bool newTrack)
{
    std::vector<pass::PricedCase> priced;
    std::unordered_set<std::string> seen;
    for_each_catalog_entry([&](const ItemCatalogEntry& entry) {
        if (entry.collection != std::string_view("Cases")) {
            return;
        }
        std::string name(entry.name);
        // The new track (20 Dec 2026) also rolls the five CS2 cases. Only
        // here: season rewards and flash rounds keep is_csgo_era_container.
        const bool cs2 = newTrack && pass::is_new_track_cs2_def(entry.defIndex);
        if (!cs2 && (!is_weapon_case_name(entry.name) || !is_csgo_era_container(entry.defIndex))) {
            return;
        }
        const long long cents = price ? price(name) : 0;
        if (cents <= 0 || !seen.insert(name).second) {
            return;
        }
        priced.push_back({std::move(name), cents});
    });
    return priced;
}

/**
 * The new track's CS2 cases as this catalog names them: the first "Cases"
 * entry of each item number in season_pass::new_track_cs2_case_defs().
 */
const std::vector<std::string>& pass_cs2_case_names()
{
    static const std::vector<std::string> names = pass::cs2_case_names_from_defs([](int def) {
        std::string found;
        for_each_catalog_entry([&](const ItemCatalogEntry& entry) {
            if (found.empty() && entry.defIndex == def && entry.collection == std::string_view("Cases")) {
                found = std::string(entry.name);
            }
        });
        return found;
    });
    return names;
}

/** The catalog def index of a case (its first entry by name), 0 when unknown. */
int pass_case_def(const std::string& name)
{
    static const std::unordered_map<std::string, int> defs = [] {
        std::unordered_map<std::string, int> map;
        for_each_catalog_entry([&map](const ItemCatalogEntry& entry) {
            if (entry.collection == std::string_view("Cases")) {
                map.emplace(std::string(entry.name), entry.defIndex);
            }
        });
        return map;
    }();
    const auto found = defs.find(name);
    return found == defs.end() ? 0 : found->second;
}

#endif  // CS_ADMIN_BUILD

}  // namespace

bool InventoryManager::is_pass_action(const std::string& action)
{
    return action == "pass_state" || action == "pass_claim";
}

// Asks the host something about the season pass.
bool InventoryManager::pass_request(const std::string& action, const std::string& body,
                                    std::vector<std::string>& linesOut, std::string& errorOut)
{
    linesOut.clear();
    errorOut.clear();
    if (!is_pass_action(action)) {
        errorOut = "Not a Season Pass action.";
        return false;
    }
    std::string localRequest;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!ready()) {
            errorOut = "Community backend is not connected.";
            return false;
        }
        if (status_.backendMode != BackendMode::HostDatabase) {
            if (!remote_call(action, own_request_header() + body, linesOut, errorOut)) {
                // A host from before the pass does not know the actions: the
                // page shows one calm "not live yet" state, not an error.
                if (errorOut.find("Unknown action") != std::string::npos) {
                    errorOut = kSeasonPassNotLive;
                }
                return false;
            }
            return true;
        }
#ifdef CS_ADMIN_BUILD
        if (status_.steamId64 == 0) {
            errorOut = "You are not signed in.";
            return false;
        }
        // This machine IS the host. The same handler the HTTP route reaches,
        // with the shared token the handler checks first -- exactly as
        // mint_request builds it.
        localRequest = "token=" + settings_.apiToken + "\n" + "steam=" + std::to_string(status_.steamId64) + "\n" +
                       "persona=" + pass_plain(status_.steamPersonaName) + "\n" +
                       "ptoken=" + identity_token_for(status_.steamId64) + "\n" + body;
        if (localRequest.back() != '\n') {
            localRequest += '\n';
        }
#endif
    }
#ifdef CS_ADMIN_BUILD
    // handle_service_request takes backendMutex_ itself; nothing here holds it.
    linesOut = pass_split_lines(handle_service_request(action, localRequest));
    if (pass_value(linesOut, "ok") != "1") {
        const std::string error = pass_value(linesOut, "error");
        errorOut = error.empty() || error == "<empty>" ? std::string("The host refused the request.") : error;
        linesOut.clear();
        return false;
    }
    return true;
#else
    (void)localRequest;
    errorOut = kSeasonPassNotLive;
    return false;
#endif
}

// The Season Pass's host half (src/inventory_pass.cpp, 6 Nov 2026): pass_state,
// pass_claim, and -- from inside the mint block, after its token, mint library
// and schema checks -- mint_pass_claim and mint_op_redeem.
std::string InventoryManager::pass_action_locked(const std::string& action, unsigned long long steamId64,
                                                 const std::vector<std::string>& lines)
{
#ifndef CS_ADMIN_BUILD
    (void)action;
    (void)steamId64;
    (void)lines;
    return pass_refuse(kSeasonPassNotLive);
#else
    const bool forGame = action == "mint_pass_claim" || action == "mint_op_redeem";
    const bool isClaim = action == "pass_claim" || action == "mint_pass_claim";
    if (action != "pass_state" && !isClaim && action != "mint_op_redeem") {
        return pass_refuse("Not a Season Pass action.");
    }
    if (!repository_ || steamId64 == 0) {
        return pass_refuse(kSeasonPassNotLive);
    }

    // ---- who it is live for -------------------------------------------------
    AdminPermissions perms;
    bool isAdmin = false;
    if (!repository_->get_admin_permissions(steamId64, perms, isAdmin)) {
        return pass_refuse("Admin lookup failed: " + repository_->last_error());
    }
    bool everyone = false;
    repository_->season_pass_everyone(everyone);  // a failed read is "admins only", the default
    if (!everyone && !isAdmin) {
        if (action == "pass_state") {
            return "ok=1\nlive=0\n";
        }
        return pass_refuse(kSeasonPassNotLiveForYou);
    }

    const long long now = static_cast<long long>(std::time(nullptr));
    const InventoryRepository::StarSeason season = repository_->star_season_at(now);
    // Which track this season runs (20 Dec 2026). A failed read is the old
    // track: it gives what it always gave and nothing is paid twice.
    int newTrackFrom = 0;
    repository_->new_pass_from_season(season.number, newTrackFrom);
    const bool newTrack = pass::new_track_for(season.number, newTrackFrom);
    std::string seasonName;
    {
        SeasonRow stored;
        bool found = false;
        if (repository_->resolve_season_at(static_cast<std::time_t>(now), stored, found) && found &&
            stored.seasonNumber == season.number) {
            seasonName = stored.displayName;
        }
        if (seasonName.empty()) {
            seasonName = season_name(season.number);
        }
    }

    InventoryRepository::StarTotals totals;
    std::map<int, std::uint32_t> masks;  // lap -> claimed tiers
    const auto read_state = [&]() {
        return repository_->star_totals(steamId64, season, totals) &&
               repository_->pass_claimed_masks(steamId64, season.number, masks);
    };
    if (!read_state()) {
        return pass_refuse("Your Season Pass could not be read: " + repository_->last_error());
    }

    MintService& mint = MintService::instance();
    // ITEM lines (and, for the game, GCITEM lines) of everything given while
    // answering this request: the auto-claimed laps and the claim itself.
    std::ostringstream given;
    int givenTiers = 0;

    // ---- a lap's six cases: stored, or rolled now and stored ---------------
    const auto lap_cases = [&](int lap, std::vector<std::string>& casesOut, std::string& errorOut) {
        bool found = false;
        if (!repository_->get_pass_lap_cases(steamId64, season.number, lap, casesOut, found)) {
            errorOut = "The lap's cases could not be read: " + repository_->last_error();
            return false;
        }
        const std::uint64_t seed = pass::lap_seed(steamId64, season.number, lap);
        if (found) {
            if (newTrack && (casesOut.size() < static_cast<std::size_t>(pass::kLapCaseSlots) ||
                             casesOut[pass::kCaseSlots].empty())) {
                // Stored with six before the new track: the three CS2 slots
                // are added once and kept (only where the row is unchanged).
                const std::vector<std::string> before = casesOut;
                const std::vector<std::string> filled = pass::with_cs2_slots(casesOut, seed, pass_cs2_case_names());
                if (!repository_->add_pass_lap_cs2_cases(steamId64, season.number, lap, before, filled) ||
                    !repository_->get_pass_lap_cases(steamId64, season.number, lap, casesOut, found) || !found) {
                    casesOut = filled;
                }
            }
            return true;
        }
        if (!sheetPriceLookup_) {
            errorOut = "This host has not loaded its price sheet yet, so it cannot roll a lap's cases. "
                       "Try again in a minute.";
            return false;
        }
        std::vector<std::string> rolled =
            pass::roll_lap_cases(seed, pass::price_bands(pass_priced_cases(sheetPriceLookup_, newTrack)));
        bool any = false;
        for (const std::string& name : rolled) {
            any = any || !name.empty();
        }
        if (!any) {
            errorOut = "The host's price sheet values none of the weapon cases the pass rolls from.";
            return false;
        }
        if (newTrack) {
            rolled = pass::with_cs2_slots(std::move(rolled), seed, pass_cs2_case_names());
        }
        if (!repository_->store_pass_lap_cases(steamId64, season.number, lap, rolled)) {
            errorOut = "The lap's cases could not be stored: " + repository_->last_error();
            return false;
        }
        // Read back: the stored roll is the one that counts (INSERT IGNORE
        // keeps the first), so every answer names the same six.
        if (!repository_->get_pass_lap_cases(steamId64, season.number, lap, casesOut, found) || !found) {
            casesOut = rolled;
        }
        return true;
    };

    // ---- one tier, given --------------------------------------------------
    struct Granted {
        std::string what;      // "10 x Chroma 2 Case", "AK-47 | ...", "+5 Stars"
        bool already = false;  // the tier had been given before; nothing was given now
    };
    const auto grant_tier = [&](int lap, int tier, bool automatic, Granted& out, std::string& errorOut) {
        out = Granted{};
        const pass::TierRule rule = pass::tier_rule(tier, newTrack);
        if (rule.tier == 0) {
            errorOut = "That tier does not exist.";
            return false;
        }
        const int count = pass::grant_item_count(rule);
        if (count > 0 && !mint.available()) {
            errorOut = mint.status();
            return false;
        }
        InventoryRepository::PassGrant grant;
        grant.steamId64 = steamId64;
        grant.season = season.number;
        grant.lap = lap;
        grant.tier = tier;
        grant.kind = pass::kind_name(rule.kind);
        grant.automatic = automatic;

        std::vector<InventoryRepository::MintedRow> rows;
        std::vector<std::string> gcLines;
        if (rule.kind == pass::Kind::Stars) {
            grant.bonusStars = pass::kBonusStars;
            grant.bonusRefKey = pass::grant_key(steamId64, season.number, lap, tier);
            out.what = "+" + std::to_string(pass::kBonusStars) + " Stars";
        } else {
            int caseDef = 0;
            std::string caseName;
            if (rule.kind == pass::Kind::Cases) {
                std::vector<std::string> cases;
                if (!lap_cases(lap, cases, errorOut)) {
                    return false;
                }
                if (rule.caseSlot >= 0 && static_cast<std::size_t>(rule.caseSlot) < cases.size()) {
                    caseName = cases[static_cast<std::size_t>(rule.caseSlot)];
                }
                caseDef = caseName.empty() ? 0 : pass_case_def(caseName);
                if (caseDef <= 0) {
                    errorOut = "Tier " + std::to_string(tier) + "'s case (" +
                               (caseName.empty() ? std::string("none") : caseName) +
                               ") is not in this host's item catalog.";
                    return false;
                }
            }
            // Rolled BEFORE anything is written: a roll that fails takes
            // nothing and gives nothing.
            for (int index = 0; index < count; ++index) {
                MintedItem made;
                const std::string uid = pass::grant_item_uid(steamId64, season.number, lap, tier, index);
                const bool rolled = rule.kind == pass::Kind::Cases
                                        ? mint.purchase(caseDef, uid, made, errorOut)
                                        : mint.pass_collection_drop(kArmorySeason, pass::drop_rarity(rule.kind), uid,
                                                                    made, errorOut);
                if (!rolled) {
                    return false;
                }
                InventoryRepository::MintedRow row;
                row.ownerSteamId = steamId64;
                row.item = made.item;
                rows.push_back(std::move(row));
                gcLines.push_back(made.gcItemLine);
            }
            if (rule.kind == pass::Kind::Cases) {
                out.what = std::to_string(count) + " x " + caseName;
            } else {
                for (std::size_t i = 0; i < rows.size(); ++i) {
                    out.what += (i == 0 ? "" : i + 1 == rows.size() ? " and " : ", ") + rows[i].item.itemName;
                }
            }
        }
        grant.detail = "Season Pass " + seasonName + ", lap " + std::to_string(lap + 1) + ", tier " +
                       std::to_string(tier) + (automatic ? " (lap ended)" : "") + ": " + out.what;

        // Rows already holding these derived uids are this grant's own (its
        // claim row was deleted by hand): the transaction adopts them, and
        // they are described from the database, not from the roll above.
        bool storedAlready = false;
        if (!rows.empty()) {
            repository_->client_uid_exists(rows.front().item.clientUid, storedAlready);
        }
        // The inventory limit (6 Dec 2026, item_limits.hpp): a tier the player
        // claims is refused while their main inventory has no room for it.
        // Nothing is lost: the tier stays claimable. A tier given because the
        // lap ended is not refused (there is nobody pressing a button to tell).
        if (!automatic && !storedAlready && !rows.empty()) {
            long long held = 0;
            if (!repository_->count_main_inventory(steamId64, kMainInventoryLimit + 1, held)) {
                errorOut = repository_->last_error();
                return false;
            }
            if (held + static_cast<long long>(rows.size()) > kMainInventoryLimit) {
                errorOut = "Your inventory is full (10,000 items). Make room first, then claim this tier again. "
                           "It stays claimable.";
                return false;
            }
        }
        int version = 0;
        if (!repository_->grant_pass_tier(grant, rows, out.already, version, errorOut)) {
            return false;
        }
        if (out.already) {
            return true;
        }
        masks[lap] |= pass::claimed_bit(tier);
        ++givenTiers;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            InventoryItem item = rows[i].item;
            std::string gcLine = gcLines[i];
            if (storedAlready) {
                InventoryItem stored;
                std::string loadError;
                if (repository_->load_minted_item(steamId64, rows[i].item.dbItemId, stored, loadError)) {
                    item = stored;
                    std::string line;
                    if (mint.gc_item_line_for_stored(stored, "pass", line, loadError)) {
                        gcLine = line;
                    }
                }
            }
            given << service_item_line(item);
            if (forGame && !gcLine.empty()) {
                given << gcLine << '\n';
            }
        }
        log_info("pass", std::to_string(steamId64) + " " + grant.detail);
        return true;
    };

    // ---- the laps that ended: everything left on them is given -------------
    const auto auto_claim = [&]() {
        // season_pass::auto_claim_plan: lap by lap, tier by tier, at most
        // kAutoClaimGrantsPerRequest now and the rest on the next request.
        for (const pass::LapTier& owed : pass::auto_claim_plan(totals.earned, masks, kAutoClaimGrantsPerRequest)) {
            Granted result;
            std::string error;
            if (!grant_tier(owed.lap, owed.tier, /*automatic=*/true, result, error)) {
                // Never fails the request: the page still shows the current
                // lap, and the next request tries again.
                log_warn("pass", "auto-claim for " + std::to_string(steamId64) + " stopped at lap " +
                                     std::to_string(owed.lap + 1) + " tier " + std::to_string(owed.tier) + ": " +
                                     error);
                return;
            }
        }
    };

    // ---- the state lines every answer carries --------------------------------
    const auto write_state = [&](std::ostringstream& out) {
        const int lap = pass::lap_of(totals.earned);
        std::vector<std::string> cases;
        std::string casesError;
        if (!lap_cases(lap, cases, casesError)) {
            // The page and the game then show their own case pictures; the
            // claim of a case tier will say what is wrong.
            log_warn("pass", "lap cases for " + std::to_string(steamId64) + ": " + casesError);
        }
        const int slots = newTrack ? pass::kLapCaseSlots : pass::kCaseSlots;
        cases.resize(static_cast<std::size_t>(slots));
        // track=2: the new track (20 Dec 2026). A launcher from before it
        // reads no track line and the first six slots only.
        out << "live=1\nseason=" << season.number << "\nseasonName=" << pass_plain(seasonName)
            << "\nearned=" << totals.earned << "\nbalance=" << totals.balance << "\nlap=" << lap
            << "\nclaimed=" << masks[lap] << "\ntrack=" << (newTrack ? 2 : 1) << '\n';
        for (int slot = 0; slot < slots; ++slot) {
            out << "case=" << slot << '\t' << pass_plain(cases[static_cast<std::size_t>(slot)]) << '\n';
        }
        for (int slot = 0; slot < slots; ++slot) {
            const std::string& name = cases[static_cast<std::size_t>(slot)];
            out << "caseDef=" << slot << '\t' << (name.empty() ? 0 : pass_case_def(name)) << '\n';
        }
        out << "everyone=" << (everyone ? 1 : 0) << '\n';
    };

    // ======================================================================
    // pass_state
    // ======================================================================
    if (action == "pass_state") {
        auto_claim();
        if (givenTiers > 0) {
            read_state();  // the +5 Stars tiers moved the balance
        }
        std::ostringstream response;
        response << "ok=1\n";
        write_state(response);
        response << given.str();
        return response.str();
    }

    // ======================================================================
    // pass_claim / mint_pass_claim
    // ======================================================================
    if (isClaim) {
        auto_claim();
        if (givenTiers > 0) {
            read_state();
        }
        const int tier = std::atoi(pass_value(lines, "tier").c_str());
        if (tier < 1 || tier > pass::kTiers) {
            return pass_refuse("That tier does not exist.");
        }
        const int lap = pass::lap_of(totals.earned);
        const std::string lapText = pass_value(lines, "lap");
        if (!lapText.empty() && std::atoi(lapText.c_str()) != lap) {
            return pass_refuse("The pass is on lap " + std::to_string(lap + 1) +
                               " now, and anything left on the lap you were looking at has been given to you. "
                               "Reopen the pass.");
        }
        const int lapEarned = pass::lap_earned(totals.earned);
        if (tier > pass::tiers_unlocked(lapEarned)) {
            return pass_refuse("Tier " + std::to_string(tier) + " unlocks at " +
                               std::to_string(tier * pass::kStarsPerTier) + " Stars into the lap. You have " +
                               std::to_string(lapEarned) + ".");
        }
        Granted result;
        bool already = pass::is_claimed(masks[lap], tier);
        if (!already) {
            std::string error;
            if (!grant_tier(lap, tier, /*automatic=*/false, result, error)) {
                return pass_refuse(error.empty() ? std::string("That drop could not be given.") : error);
            }
            already = result.already;
        }
        read_state();
        int version = 0;
        repository_->get_inventory_version(steamId64, version);
        std::ostringstream response;
        response << "ok=1\nversion=" << version << '\n';
        if (already) {
            response << "already=1\nmessage=Tier " << tier << " of this lap was already claimed.\n";
        } else {
            response << "message=" << pass_plain("You claimed tier " + std::to_string(tier) + ": " + result.what + ".")
                     << '\n';
        }
        write_state(response);
        response << given.str();
        const std::string key = pass_value(lines, "key");
        log_debug("pass", action + " tier " + std::to_string(tier) + " lap " + std::to_string(lap + 1) + " for " +
                              std::to_string(steamId64) + (already ? " (already)" : "") +
                              (key.empty() ? std::string() : " key " + pass_plain(key.substr(0, 64))));
        return response.str();
    }

    // ======================================================================
    // mint_op_redeem: the Armory
    // ======================================================================
    const long long seasonAsked = std::strtoll(pass_value(lines, "season").c_str(), nullptr, 10);
    if (seasonAsked != static_cast<long long>(kArmorySeason)) {
        return pass_refuse("The Armory sells season " + std::to_string(kArmorySeason) + "'s items only.");
    }
    const std::uint32_t redeemId =
        static_cast<std::uint32_t>(std::strtoul(pass_value(lines, "redeem").c_str(), nullptr, 10));
    const long long cost = std::strtoll(pass_value(lines, "cost").c_str(), nullptr, 10);
    const std::string uid = pass_value(lines, "uid");
    if (uid.size() != 32) {
        return pass_refuse("Malformed idempotency key.");
    }

    // A repeat of a purchase that went through is answered with its item,
    // whatever has changed since (the price, the balance): checked first.
    bool repeat = false;
    if (!repository_->client_uid_exists(uid, repeat)) {
        return pass_refuse("Armory lookup failed: " + repository_->last_error());
    }
    InventoryRepository::MintedRow row;
    row.ownerSteamId = steamId64;
    row.item.clientUid = uid;
    std::string gcLine;
    std::string itemName;
    long long points = 0;
    bool replay = repeat;
    int version = 0;
    if (!repeat) {
        MintService::Redeemable entry;
        std::string error;
        if (!mint.season_redeemable(kArmorySeason, redeemId, entry, error)) {
            return pass_refuse("That Armory item is not sold on this host (" + error + ").");
        }
        if (entry.points == 0) {
            // The hidden 0-point entries are the pass page's claim buttons,
            // which come in as mint_pass_claim -- never as a purchase.
            return pass_refuse("That entry is not for sale.");
        }
        points = static_cast<long long>(entry.points);
        if (cost != points) {
            return pass_refuse("That costs " + std::to_string(points) + " Stars on this host, not " +
                               std::to_string(cost) + ". Reopen the Armory. Nothing was spent.");
        }
        if (totals.balance < points) {
            return pass_refuse("You need " + std::to_string(points) + " Stars for that and have " +
                               std::to_string(totals.balance < 0 ? 0 : totals.balance) + ". Nothing was spent.");
        }
        // The inventory limit (6 Dec 2026, item_limits.hpp): no Armory
        // item while the main inventory is full. Nothing is spent.
        {
            long long held = 0;
            if (!repository_->count_main_inventory(steamId64, kMainInventoryLimit + 1, held)) {
                return pass_refuse("Your inventory could not be counted. Nothing was spent.");
            }
            if (held >= kMainInventoryLimit) {
                return pass_refuse("Your inventory is full (10,000 items). Make room first. Nothing was spent.");
            }
        }
        MintedItem made;
        if (!mint.roll_reward(entry.itemName, uid, made, error)) {
            return pass_refuse(error.empty() ? std::string("The Armory roll failed. Nothing was spent.") : error);
        }
        row.item = made.item;
        gcLine = made.gcItemLine;
        itemName = made.item.itemName;
        InventoryRepository::ArmoryRedeem redeem;
        redeem.steamId64 = steamId64;
        redeem.season = season;
        redeem.points = points;
        redeem.detail = "Armory: " + entry.itemName;
        if (!repository_->redeem_armory(redeem, row, replay, version, error)) {
            return pass_refuse(error);
        }
    }
    if (replay) {
        // The first attempt's item, described from the database -- never the
        // roll this request may have made before it found the uid.
        if (row.item.dbItemId <= 0) {
            std::unordered_map<std::string, long long> found;
            if (!repository_->find_client_uids({uid}, found) || found.empty()) {
                return pass_refuse("Replay failed: " + repository_->last_error());
            }
            row.item.dbItemId = found.begin()->second;
        }
        InventoryItem stored;
        std::string error;
        if (!repository_->load_minted_item(steamId64, row.item.dbItemId, stored, error)) {
            return pass_refuse("Replay failed: " + error);
        }
        row.item = stored;
        itemName = stored.itemName;
        if (!mint.gc_item_line_for_stored(stored, "armory", gcLine, error)) {
            return pass_refuse("Replay failed: " + error);
        }
        repository_->get_inventory_version(steamId64, version);
    }
    read_state();
    std::ostringstream response;
    response << "ok=1\nversion=" << version << '\n';
    if (replay) {
        response << "replay=1\n";
    }
    response << "message="
             << pass_plain(replay ? "You already bought " + itemName + "."
                                  : "You bought " + itemName + " for " + std::to_string(points) + " Stars.")
             << '\n';
    write_state(response);
    response << service_item_line(row.item) << gcLine << '\n';
    if (!replay) {
        log_info("pass", std::to_string(steamId64) + " Armory: " + itemName + " for " + std::to_string(points) +
                             " Stars (redeem " + std::to_string(redeemId) + ")");
    }
    return response.str();
#endif
}

}  // namespace cs
