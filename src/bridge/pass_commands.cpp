// ---------------------------------------------------------------------------
// The Season Pass: "pass/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "item_json.hpp"

namespace cs {
namespace bridge {

// Registers the commands for the season pass.
void register_pass_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    InventoryPricing& pricing = context.pricing;
    InventoryPriceCache& prices = context.prices;
    ItemImageResolver& images = context.images;
    const auto trade_item_json = make_trade_item_json(pricing, prices, images);

    // -- the Season Pass (6 Nov 2026) ---------------------------------------
    //
    // The pass page (pages/SeasonPass.tsx). The rules are in
    // season_pass.hpp and the host conversation in src/inventory_pass.cpp.
    // The page draws what arrives here and sends a tier number back; the host
    // decides everything else -- Stars, laps, which cases, what a claim gives.
    //
    // `pass/state` answers the page's whole model: the season, Stars earned
    // and spendable, the lap, and the twenty tiers with what each one drops
    // and whether it is locked, claimable or claimed. The cases are the host's
    // own names (rolled per player per lap); their artwork goes through the
    // path every other item picture takes.
    //
    // PREVIEW (an admin's launcher only): with `preview: true` the model is
    // built HERE from `previewEarned` Stars, a seed from the account and the
    // price sheet's own bands, so the page can be seen and judged before the
    // host has the pass. The answer says `preview: true` and nothing in it can
    // be claimed.
    //
    // A host without the pass answers kSeasonPassNotLive, which comes back
    // as `available: false` with the reason -- a calm page, not an error.

    /** The artwork key of a catalog name, through the same path the shop uses: the row a grant would insert, built and thrown away. */
    const auto art_key_of = [&images](const std::string& catalogName) -> std::string {
        GrantSpec preview;
        preview.catalogName = catalogName;
        preview.quantity = 1;
        std::vector<InventoryItem> items;
        std::string error;
        if (!build_grant_items(preview, items, error) || items.empty()) {
            return std::string();
        }
        images.remember(items.front());
        return ItemImageResolver::cache_key(items.front());
    };

    /**
     * The twenty tiers as the page draws them, from the lap's Stars, its
     * claimed mask and its six rolled case names.
     */
    const auto pass_tiers_json = [&pricing, art_key_of](int lapEarned, std::uint32_t claimedMask,
                                                        const std::vector<std::string>& caseNames,
                                                        const CurrencyDefinition& currency, bool newTrack,
                                                        long long& claimableOut) {
        namespace pass = cs::season_pass;
        json::Value tiers = json::Value::array();
        claimableOut = 0;
        const int unlocked = pass::tiers_unlocked(lapEarned);
        for (int tier = 1; tier <= pass::kTiers; ++tier) {
            const pass::TierRule rule = pass::tier_rule(tier, newTrack);
            json::Value row = json::Value::object();
            row.set("tier", tier);
            row.set("stars", rule.stars);
            row.set("milestone", rule.milestone);
            const char* kind = "collection";
            switch (rule.kind) {
            case pass::Kind::Cases: kind = "cases"; break;
            case pass::Kind::Stars: kind = "stars"; break;
            case pass::Kind::Collection: kind = "collection"; break;
            case pass::Kind::Classified: kind = "classified"; break;
            case pass::Kind::Covert: kind = "covert"; break;
            }
            row.set("kind", std::string(kind));
            if (rule.kind == pass::Kind::Cases) {
                const std::string name = static_cast<std::size_t>(rule.caseSlot) < caseNames.size()
                                             ? caseNames[static_cast<std::size_t>(rule.caseSlot)]
                                             : std::string();
                row.set("count", rule.caseCount);
                row.set("caseName", name);
                const auto found = name.empty() ? catalog_by_exact_name().end() : catalog_by_exact_name().find(name);
                const cs::ItemCatalogEntry* resolved = found == catalog_by_exact_name().end() ? nullptr : found->second;
                row.set("rarity", resolved ? to_string(resolved->rarity) : std::string());
                row.set("artKey", name.empty() ? std::string() : art_key_of(name));
                // What the stack is worth at the sheet, for the card's line
                // under the name. 0 when the sheet cannot value the case.
                const long long each = name.empty() ? 0 : pricing.sheet_cents_for_key(name);
                set_money(row, "value", each > 0 ? each * rule.caseCount : 0, currency);
            } else if (rule.kind == pass::Kind::Stars) {
                row.set("count", pass::kBonusStars);
            } else if (rule.kind == pass::Kind::Collection) {
                row.set("count", rule.drops);  // 2 on the new track's tiers 5, 12 and 18
            }
            const bool isUnlocked = tier <= unlocked;
            const bool claimed = pass::is_claimed(claimedMask, tier);
            row.set("state", std::string(!isUnlocked ? "locked" : claimed ? "claimed" : "claimable"));
            row.set("starsToGo", pass::stars_to_tier(lapEarned, tier));
            if (isUnlocked && !claimed) {
                ++claimableOut;
            }
            tiers.push_back(std::move(row));
        }
        return tiers;
    };

    dispatcher.register_command("pass/state", Thread::Background,
        [&host, &dispatcher, &pricing, pass_tiers_json](const json::Value& params, Responder responder) {
            namespace pass = cs::season_pass;
            const CurrencyDefinition& currency = display_currency();
            json::Value result = json::Value::object();
            result.set("perTier", pass::kStarsPerTier);
            result.set("perLap", pass::kStarsPerLap);
            result.set("tierCount", pass::kTiers);

            bool signedIn = false;
            host.run_on_state_thread([&]() {
                signedIn = host.state().current_player() != nullptr;
            });
            result.set("signedIn", signedIn);
            if (!signedIn) {
                result.set("available", false);
                result.set("reason", std::string("Sign in to see your Season Pass."));
                responder.ok(std::move(result));
                return;
            }

            long long earned = 0;
            long long balance = 0;
            std::uint32_t claimedMask = 0;
            long long seasonNumber = 0;
            std::string seasonName;
            std::vector<std::string> caseNames(pass::kLapCaseSlots);
            // The new track (20 Dec 2026): the host says track=2. The preview
            // shows the new track, which is what an admin is judging now.
            bool newTrack = false;
            const bool preview = params["preview"].as_bool(false) && host.inventory().status().isAdmin;
            if (preview) {
                // The season the shop shows, for the name; nothing else of the
                // shop's is read.
                SeasonRow season;
                std::vector<FlashRoundRow> flash;
                std::string error;
                host.inventory().shop_state(std::time(nullptr), season, flash, error);
                seasonNumber = season.seasonNumber;
                seasonName = season.displayName.empty() ? season_name(season.seasonNumber) : season.displayName;
                earned = std::clamp<long long>(params["previewEarned"].as_integer(37), 0, 100000);
                balance = 10000;
                // The lap's cases from the sheet's own bands: every priced
                // CS:GO-era weapon case, cut six ways by price.
                newTrack = true;
                std::vector<pass::PricedCase> priced;
                std::unordered_set<std::string> seen;
                for (const cs::ItemCatalogEntry& entry : all_catalog_entries()) {
                    if (entry.collection != std::string_view("Cases")) {
                        continue;
                    }
                    std::string name(entry.name);
                    // As the host's pass_priced_cases: the new track also
                    // rolls the five CS2 cases.
                    const bool cs2 = newTrack && pass::is_new_track_cs2_def(entry.defIndex);
                    if (!cs2 && (!is_weapon_case(entry.name) || !is_csgo_era_container(entry.defIndex))) {
                        continue;
                    }
                    const long long cents = pricing.sheet_cents_for_key(name);
                    if (cents <= 0 || !seen.insert(name).second) {
                        continue;
                    }
                    priced.push_back({std::move(name), cents});
                }
                const int lap = pass::lap_of(earned);
                const std::uint64_t seed =
                    pass::lap_seed(host.inventory().status().steamId64, static_cast<int>(seasonNumber), lap);
                // The CS2 slots by item number, named as this catalog names
                // them: the host's pass_cs2_case_names does the same.
                const std::vector<std::string> cs2Names = pass::cs2_case_names_from_defs([](int def) {
                    for (const cs::ItemCatalogEntry& entry : all_catalog_entries()) {
                        if (entry.defIndex == def && entry.collection == std::string_view("Cases")) {
                            return std::string(entry.name);
                        }
                    }
                    return std::string();
                });
                caseNames = pass::with_cs2_slots(pass::roll_lap_cases(seed, pass::price_bands(std::move(priced))), seed,
                                                 cs2Names);
                // Every unlocked tier but the newest two is shown claimed, so
                // the page has all three states to show at once.
                const int unlocked = pass::tiers_unlocked(pass::lap_earned(earned));
                for (int tier = 1; tier <= unlocked - 2; ++tier) {
                    claimedMask |= pass::claimed_bit(tier);
                }
            } else {
                std::vector<std::string> lines;
                std::string error;
                if (!host.inventory().pass_request("pass_state", std::string(), lines, error)) {
                    result.set("available", false);
                    result.set("reason", error.empty() ? std::string(InventoryManager::kSeasonPassNotLive) : error);
                    result.set("notLive", error == InventoryManager::kSeasonPassNotLive);
                    responder.ok(std::move(result));
                    return;
                }
                const auto value = [&lines](const char* key) {
                    const std::string prefix = std::string(key) + "=";
                    for (const std::string& line : lines) {
                        if (line.rfind(prefix, 0) == 0) {
                            return line.substr(prefix.size());
                        }
                    }
                    return std::string();
                };
                // 6 Nov 2026: a host with the pass answers live=0 for a
                // player it is not live for yet (admins first, then the
                // admin switch for everyone) -- the same calm page as a host
                // without the pass.
                if (value("live") == "0") {
                    result.set("available", false);
                    result.set("reason", std::string(InventoryManager::kSeasonPassNotLiveForYou));
                    result.set("notLive", true);
                    responder.ok(std::move(result));
                    return;
                }
                // Anything the host gave while answering (the tiers of a lap
                // that ended, claimed for the player) arrives as ITEM lines:
                // into the launcher's copy the way a claim's items are.
                {
                    std::vector<InventoryItem> autoClaimed;
                    for (const std::string& line : lines) {
                        InventoryItem item;
                        if (line.rfind("ITEM\t", 0) == 0 && InventoryManager::parse_service_item_line(line, item)) {
                            autoClaimed.push_back(std::move(item));
                        }
                    }
                    if (!autoClaimed.empty()) {
                        host.run_on_state_thread([&]() {
                            host.state().adopt_host_minted_items(autoClaimed);
                        });
                        dispatcher.emit("inventory.changed");
                    }
                }
                seasonNumber = std::strtoll(value("season").c_str(), nullptr, 10);
                seasonName = value("seasonName");
                if (seasonName.empty()) {
                    seasonName = season_name(static_cast<int>(seasonNumber));
                }
                earned = std::strtoll(value("earned").c_str(), nullptr, 10);
                balance = std::strtoll(value("balance").c_str(), nullptr, 10);
                claimedMask = static_cast<std::uint32_t>(std::strtoul(value("claimed").c_str(), nullptr, 10));
                newTrack = value("track") == "2";
                for (const std::string& line : lines) {
                    if (line.rfind("case=", 0) != 0) {
                        continue;
                    }
                    const std::size_t tab = line.find('\t');
                    if (tab == std::string::npos) {
                        continue;
                    }
                    const long long slot = std::strtoll(line.c_str() + 5, nullptr, 10);
                    if (slot >= 0 && slot < pass::kLapCaseSlots) {
                        caseNames[static_cast<std::size_t>(slot)] = line.substr(tab + 1);
                    }
                }
            }

            const int lap = pass::lap_of(earned);
            const int lapEarned = pass::lap_earned(earned);
            long long claimable = 0;
            json::Value tiers = pass_tiers_json(lapEarned, claimedMask, caseNames, currency, newTrack, claimable);

            result.set("available", true);
            result.set("preview", preview);
            {
                json::Value season = json::Value::object();
                season.set("number", seasonNumber);
                season.set("displayName", seasonName);
                result.set("season", std::move(season));
            }
            result.set("earned", earned);
            result.set("balance", balance);
            result.set("lap", static_cast<long long>(lap + 1));  // shown 1-based
            result.set("lapEarned", static_cast<long long>(lapEarned));
            result.set("tierUnlocked", static_cast<long long>(pass::tiers_unlocked(lapEarned)));
            const int next = pass::next_tier(lapEarned);
            if (next > 0) {
                json::Value nextDrop = json::Value::object();
                nextDrop.set("tier", next);
                nextDrop.set("starsToGo", pass::stars_to_tier(lapEarned, next));
                result.set("nextDrop", std::move(nextDrop));
            } else {
                result.set("nextDrop", json::Value());
            }
            result.set("claimable", claimable);
            result.set("tiers", std::move(tiers));
            responder.ok(std::move(result));
        });

    /**
     * Claims one tier of the current lap. `tier` 1..20; `requestKey` is the
     * page's key for this press (up to 64 of A-Z a-z 0-9 and hyphen), sent
     * again unchanged on a retry so the host gives the drop once. Answers
     * the host's message, the new Star balance and the items given, which
     * are adopted into the launcher's copy the way a purchase is.
     */
    dispatcher.register_command("pass/claim", Thread::Background,
        [&host, &dispatcher, trade_item_json](const json::Value& params, Responder responder) {
            namespace pass = cs::season_pass;
            const long long tier = params["tier"].as_integer(0);
            if (tier < 1 || tier > pass::kTiers) {
                responder.fail("That tier does not exist.");
                return;
            }
            if (params["preview"].as_bool(false)) {
                responder.fail("This is a preview: nothing is given until the community host has the pass.");
                return;
            }
            const std::string requestKey = trim_copy(params["requestKey"].as_string());
            if (!requestKey.empty() && !valid_request_key(requestKey)) {
                responder.fail("The claim request was not valid. Reopen the page and try again.");
                return;
            }
            std::ostringstream body;
            body << "tier=" << tier << '\n';
            if (!requestKey.empty()) {
                body << "key=" << requestKey << '\n';
            }
            std::vector<std::string> lines;
            std::string error;
            if (!host.inventory().pass_request("pass_claim", body.str(), lines, error)) {
                responder.fail(error.empty() ? "The host refused the claim." : error);
                return;
            }
            std::vector<InventoryItem> given;
            long long balance = -1;
            std::string message;
            for (const std::string& line : lines) {
                InventoryItem item;
                if (line.rfind("ITEM\t", 0) == 0 && InventoryManager::parse_service_item_line(line, item)) {
                    given.push_back(std::move(item));
                } else if (line.rfind("balance=", 0) == 0) {
                    balance = std::strtoll(line.c_str() + 8, nullptr, 10);
                } else if (line.rfind("message=", 0) == 0) {
                    message = line.substr(8);
                }
            }
            if (!given.empty()) {
                host.run_on_state_thread([&]() {
                    host.state().adopt_host_minted_items(given);
                });
            }
            const CurrencyDefinition& currency = display_currency();
            json::Value items = json::Value::array();
            for (const InventoryItem& item : given) {
                items.push_back(trade_item_json(item, currency));
            }
            json::Value result = json::Value::object();
            result.set("tier", tier);
            result.set("message", message.empty() ? "Tier " + std::to_string(tier) + " claimed." : message);
            result.set("balance", balance);
            result.set("items", std::move(items));
            responder.ok(std::move(result));
            if (!given.empty()) {
                dispatcher.emit("inventory.changed");
            }
            // The game's pass page and Armory read the same state from
            // inventory.txt; this rewrites it now rather than in a minute.
            host.notify_pass_changed();
        });
}

}  // namespace bridge
}  // namespace cs
