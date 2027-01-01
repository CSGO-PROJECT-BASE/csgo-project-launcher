// ---------------------------------------------------------------------------
// Quick open, many containers at once: "inventory/quick-open".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "item_json.hpp"
#include "csgo_project/price_wait.hpp"

namespace cs {
namespace bridge {

// Registers the commands for opening many cases at once.
void register_quick_open_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    InventoryPricing& pricing = context.pricing;
    InventoryPriceCache& prices = context.prices;
    ItemImageResolver& images = context.images;
    const auto drop_json = make_drop_json(images);

    // -- quick open (5 Oct 2026) --------------------------------------------
    //
    // "Open every case I am holding", from the launcher, with the game closed.
    // A convenience: a stack of a hundred cases is otherwise a hundred
    // trips through the in-game unbox animation.
    //
    // NOTHING NEW ON THE HOST. Each container goes through the SAME
    // `mint_unbox` request the game sends through the mint bridge -- one
    // container, one idempotency key, one host transaction -- so the odds,
    // the ledger (mint_events), the integrity checks and the wallet are
    // exactly what an in-game unbox gets. The host on the VPS does not need
    // redeploying for this; it only ever sees requests it already answers.
    // The cost of that choice is one round trip per container, which for a
    // remote host is a few hundred milliseconds each.
    //
    // THE RUN IS NOT THE REQUEST. The page's bridge gives a native call 15
    // seconds; two hundred cases take minutes. So a real run is STARTED by
    // this command -- it answers at once with the plan and `started: true`
    // -- and carried out on its own thread, which reports each container on
    // `inventory.quick-open.progress` and the whole haul on
    // `inventory.quick-open.finished`. The finished payload is also kept as the
    // last result, and `status: true` reads it back (with whether a run is
    // still going), so a page that was closed and reopened mid-run still gets
    // its card. One run at a time: a second start while one is going is
    // refused, not queued.
    //
    // `scope` is "all" (every case, capsule, souvenir and collection package
    // -- anything the catalog files under "Cases") or "cases" (only the
    // weapon cases, by name: is_weapon_case). Gift packages are never
    // included: they are opened FOR other players through mint_gift, and an
    // unbox of one would roll its loot list for the opener.
    //
    // SKIPPED, and reported: locked items (the padlock is the player's own
    // "never touch this"), trade-locked ones (the host refuses those as
    // inputs), items inside a storage unit, and anything with no host row
    // yet (the host cannot open a case it has not stored).
    //
    // `dryRun` answers with the plan and opens nothing: how many, of what.
    // The real run adopts each host answer the way the shop purchase and the
    // mint bridge do (remove the consumed crate, adopt the minted item), in
    // small batches so the grid fills in while a long run is still going.
    //
    // A refusal naming a loot-list problem ("has no loot list" -- a container
    // this host's items_game cannot open) is remembered BY NAME and every
    // other copy of that container is skipped without asking, because each
    // such ask files an integrity event against the player. Any other refusal
    // is per item. Three refusals in a row stop the run: that shape is a host
    // that has gone away, not three unlucky cases.
    struct QuickOpenState {
        std::mutex mutex;
        bool running = false;
        json::Value last;  // the most recent finished run's result; null until one has
    };
    const auto quickOpen = std::make_shared<QuickOpenState>();

    dispatcher.register_command("inventory/quick-open", Thread::Background,
        [&host, &dispatcher, &game, &prices, &pricing, drop_json, quickOpen](const json::Value& params,
                                                                              Responder responder) {
            // ---- "where is it up to?" ------------------------------------
            if (params["status"].as_bool(false)) {
                json::Value payload = json::Value::object();
                std::lock_guard<std::mutex> lock(quickOpen->mutex);
                payload.set("running", quickOpen->running);
                payload.set("last", quickOpen->last);
                payload.set("message", std::string());
                responder.ok(std::move(payload));
                return;
            }

            const std::string scope = params["scope"].as_string_or("all");
            const bool dryRun = params["dryRun"].as_bool(false);
            if (scope != "all" && scope != "cases") {
                responder.fail("Choose what to open: every container, or weapon cases only.");
                return;
            }
            const bool weaponCasesOnly = scope == "cases";
            if (game.running()) {
                responder.fail("Close the game first. Quick open works on the launcher's copy of your "
                               "inventory, and a running game holds its own.");
                return;
            }

            // The container predicate. Catalog-driven so a souvenir package, a
            // sticker capsule and a collection package all count as
            // containers without a list of name patterns to maintain.
            const auto openable = [weaponCasesOnly](const InventoryItem& item) -> bool {
                if (is_storage_unit(item) || is_stored_in_unit(item)) {
                    return false;
                }
                const auto& index = catalog_by_exact_name();
                const auto found = index.find(item.itemName);
                if (found == index.end() || found->second == nullptr) {
                    return false;
                }
                if (found->second->collection != "Cases") {
                    return false;
                }
                // Gift Package (1210), Pallet of Presents (1211), Audience
                // Participation Parcel (1215): mint_gift's inputs, not an unbox's.
                switch (found->second->defIndex) {
                    case 1210:
                    case 1211:
                    case 1215:
                        return false;
                    default:
                        break;
                }
                if (item.itemName.find("Gift Package") != std::string::npos ||
                    item.itemName.find("Pallet of Presents") != std::string::npos) {
                    return false;
                }
                return !weaponCasesOnly || is_weapon_case(item.itemName);
            };

            struct Candidate {
                long long dbItemId = 0;
                std::string name;
                // 18 Oct 2026: what the container itself is worth (US cents),
                // for the run's spent / returned / ROI; -1 when no source has
                // a price for it.
                long long cents = -1;
            };
            std::vector<Candidate> candidates;
            int skippedLocked = 0;
            int skippedTradeLocked = 0;
            int skippedUnbacked = 0;
            const std::time_t now = std::time(nullptr);
            host.run_on_state_thread([&]() {
                for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                    if (!openable(item)) {
                        continue;
                    }
                    if (item.locked) {
                        ++skippedLocked;
                        continue;
                    }
                    if (item.tradeLockUntil > static_cast<long long>(now)) {
                        ++skippedTradeLocked;
                        continue;
                    }
                    if (item.dbItemId <= 0) {
                        ++skippedUnbacked;
                        continue;
                    }
                    // Priced the way the haul is: the lookup cache, else the
                    // local sheet.
                    long long crateCents = -1;
                    const InventoryPriceCache::Price cratePrice = prices.lookup(item);
                    if (cratePrice.known && cratePrice.cents > 0) {
                        crateCents = cratePrice.cents;
                    } else if (const long long local = pricing.local_cents(item); local > 0) {
                        crateCents = local;
                    }
                    candidates.push_back({ item.dbItemId, item.itemName, crateCents });
                }
            });

            // 8 Nov 2026: at most 5,000 containers in one quick open (the
            // owner's limit). The newest come first (MostRecent), and the
            // rest stay in the inventory for the next run; the plan says how
            // many were held back.
            constexpr std::size_t kMaxQuickOpen = 5000;
            long long heldBack = 0;
            if (candidates.size() > kMaxQuickOpen) {
                heldBack = static_cast<long long>(candidates.size() - kMaxQuickOpen);
                candidates.resize(kMaxQuickOpen);
            }
            const std::string heldBackNote =
                heldBack > 0 ? " Quick open takes up to 5,000 at a time; " + std::to_string(heldBack) +
                                   " more are left for the next run."
                             : std::string();

            // What the plan is made of, most numerous first, for the confirm
            // line ("12x Chroma 3 Case, 3x Antwerp 2022 Legends Sticker Capsule").
            std::map<std::string, int> countByName;
            for (const Candidate& candidate : candidates) {
                ++countByName[candidate.name];
            }
            std::vector<std::pair<std::string, int>> kinds(countByName.begin(), countByName.end());
            std::sort(kinds.begin(), kinds.end(), [](const auto& a, const auto& b) {
                return a.second != b.second ? a.second > b.second : a.first < b.first;
            });

            json::Value skipped = json::Value::object();
            skipped.set("locked", static_cast<long long>(skippedLocked));
            skipped.set("tradeLocked", static_cast<long long>(skippedTradeLocked));
            skipped.set("unbacked", static_cast<long long>(skippedUnbacked));
            skipped.set("overLimit", heldBack);
            json::Value kindsJson = json::Value::array();
            for (const auto& [name, count] : kinds) {
                json::Value row = json::Value::object();
                row.set("name", name);
                row.set("count", static_cast<long long>(count));
                kindsJson.push_back(std::move(row));
            }
            const auto plural = [](long long n, const char* one, const char* many) {
                return std::to_string(n) + " " + (n == 1 ? one : many);
            };

            // The plan, which both answers carry: the dry run as its whole
            // answer, the real run as the shape of what it has just started.
            json::Value payload = json::Value::object();
            payload.set("scope", scope);
            payload.set("count", static_cast<long long>(candidates.size()));
            payload.set("kinds", kindsJson);
            payload.set("skipped", skipped);
            {
                std::lock_guard<std::mutex> lock(quickOpen->mutex);
                payload.set("running", quickOpen->running);
            }
            // 18 Oct 2026: what the plan's containers are worth, for the
            // confirm line and the run's ROI.
            {
                long long casesCents = 0;
                long long casesUnpriced = 0;
                for (const Candidate& candidate : candidates) {
                    if (candidate.cents > 0) {
                        casesCents += candidate.cents;
                    } else {
                        ++casesUnpriced;
                    }
                }
                payload.set("casesValueCents", casesCents);
                payload.set("casesValue", format_currency_value(casesCents, display_currency()));
                payload.set("casesUnpriced", casesUnpriced);
            }

            if (dryRun) {
                payload.set("message", candidates.empty()
                    ? std::string(weaponCasesOnly ? "No weapon cases to open." : "No containers to open.")
                    : plural(static_cast<long long>(candidates.size()),
                             weaponCasesOnly ? "weapon case" : "container",
                             weaponCasesOnly ? "weapon cases" : "containers") + " would be opened." + heldBackNote);
                responder.ok(std::move(payload));
                return;
            }
            if (candidates.empty()) {
                responder.fail(weaponCasesOnly ? "No weapon cases to open." : "No containers to open.");
                return;
            }

            // ---- start the run ---------------------------------------------
            {
                std::lock_guard<std::mutex> lock(quickOpen->mutex);
                if (quickOpen->running) {
                    responder.fail("A quick open is already running - wait for it to finish.");
                    return;
                }
                quickOpen->running = true;
            }
            payload.set("started", true);
            payload.set("message", "Opening " + plural(static_cast<long long>(candidates.size()),
                                                        weaponCasesOnly ? "weapon case" : "container",
                                                        weaponCasesOnly ? "weapon cases" : "containers") + "\xE2\x80\xA6" +
                                   heldBackNote);
            responder.ok(payload);

            // Everything the thread needs, BY VALUE: the request and its
            // responder are gone the moment this returns. The references
            // (host, dispatcher, prices, pricing, and images inside drop_json)
            // live as long as the launcher, like the other detached helpers in
            // this file.
            const CurrencyDefinition currency = display_currency();
            const unsigned long long selfSteamId = host.inventory().status().steamId64;
            const std::string selfName = host.inventory().status().steamPersonaName;

            // 19 Oct 2026, the INSTA FILTER: what the page asked to be quick
            // sold straight back as soon as the run ends. Absent or
            // enabled:false = the run keeps everything, exactly as before.
            //   rarities      the launcher's rarity words to sell ("Mil-Spec"...)
            //   skins/stickers which kinds may be sold (skins only by default)
            //   maxPrice      sell only items worth at most this, in the
            //                 DISPLAY currency (0 = any price)
            //   keepStatTrak / keepSouvenir   never sell those (default on)
            //   keepFloatUnder  never sell a skin with a float below this
            //   minRatePercent  stop selling once the quick-sell rate (which
            //                 wears down with use) falls below this
            struct InstaRules {
                bool on = false;
                std::set<std::string> rarities;
                bool skins = true;
                bool stickers = false;
                long long maxCents = 0;  // US cents; 0 = no ceiling
                bool keepStatTrak = true;
                bool keepSouvenir = true;
                double keepFloatUnder = 0.0;
                long long minRateBp = 0;
            };
            InstaRules insta;
            {
                const json::Value& rules = params["insta"];
                if (rules.is_object() && rules["enabled"].as_bool(false)) {
                    static const std::set<std::string> kRarityWords = {
                        "Consumer", "Industrial", "Mil-Spec", "Restricted",
                        "Classified", "Covert", "Contraband", "Gold",
                    };
                    for (const json::Value& word : rules["rarities"].items()) {
                        if (kRarityWords.count(word.as_string()) != 0) {
                            insta.rarities.insert(word.as_string());
                        }
                    }
                    insta.skins = rules["skins"].as_bool(true);
                    insta.stickers = rules["stickers"].as_bool(false);
                    const double maxPrice = rules["maxPrice"].as_number(0.0);
                    if (maxPrice > 0.0 && currency.rateFromUsd > 0.0) {
                        insta.maxCents = std::max<long long>(
                            1, std::llround(maxPrice / currency.rateFromUsd * 100.0));
                    }
                    insta.keepStatTrak = rules["keepStatTrak"].as_bool(true);
                    insta.keepSouvenir = rules["keepSouvenir"].as_bool(true);
                    insta.keepFloatUnder = std::clamp(rules["keepFloatUnder"].as_number(0.0), 0.0, 1.0);
                    insta.minRateBp = std::clamp<long long>(
                        std::llround(rules["minRatePercent"].as_number(0.0) * 100.0), 0, 10000);
                    insta.on = !insta.rarities.empty() && (insta.skins || insta.stickers);
                }
            }

            std::thread([&host, &dispatcher, &prices, &pricing, drop_json, quickOpen, candidates, scope,
                         kindsJson, skipped, currency, selfSteamId, selfName, plural, insta]() {
                // 18 Oct 2026: no backend saves while this runs. Every case it
                // opens is already stored on the host; a save mid-run only ever
                // pushed a snapshot the host had moved past (and was ~half of
                // a long run's time). One save goes out when the hold ends.
                const InventoryManager::BulkMintRun hold(host.inventory());

                std::vector<json::Value> opened;             // drop_json rows, in the order they came
                std::vector<long long> instaPicks;           // dbItemIds the insta filter matched
                json::Value failures = json::Value::array(); // { name, reason }
                std::unordered_set<std::string> refusedNames;
                std::vector<InventoryItem> mintedBatch;
                std::vector<long long> consumedBatch;
                long long openedCount = 0;
                long long failedCount = 0;
                long long skippedRefused = 0;
                long long totalCents = 0;    // of the priced items
                long long unpricedCount = 0; // items no source has a price for
                int consecutiveFailures = 0;
                std::string stopReason;
                constexpr std::size_t kAdoptBatch = 20;  // one-at-a-time mode only
                constexpr int kStopAfterConsecutiveFailures = 3;

                // 18 Oct 2026, the live screen: what the opened containers
                // were worth (spent), what came out (totalCents above) and the
                // dearest pulls so far, best first.
                constexpr std::size_t kTopPulls = 10;
                long long spentCents = 0;
                long long unpricedCases = 0;
                std::vector<std::pair<long long, json::Value>> topPulls;
                const auto top_json = [&]() {
                    json::Value list = json::Value::array();
                    for (const auto& entry : topPulls) {
                        list.push_back(entry.second);
                    }
                    return list;
                };
                const auto set_money_totals = [&](json::Value& out) {
                    out.set("spentCents", spentCents);
                    out.set("spent", format_currency_value(spentCents, currency));
                    out.set("valueCents", totalCents);
                    out.set("value", format_currency_value(totalCents, currency));
                    // ROI on what is priced: (returned - spent) / spent.
                    out.set("roiPercent", spentCents > 0
                        ? json::Value(static_cast<double>(totalCents - spentCents) * 100.0 /
                                      static_cast<double>(spentCents))
                        : json::Value());
                    out.set("unpricedCases", unpricedCases);
                    out.set("unpricedItems", unpricedCount);
                };

                // Every container's idempotency key, fixed for the whole run.
                // A batch asked again after a lost answer -- or retried one
                // container at a time -- then REPLAYS what the host already
                // did instead of opening anything twice.
                std::vector<std::string> uids;
                uids.reserve(candidates.size());
                for (std::size_t i = 0; i < candidates.size(); ++i) {
                    uids.push_back(generate_client_uid());
                }

                // inventory.changed at most every 1.5 s while the run goes: each
                // one makes the page re-read the inventory, float ranks,
                // missions and the team, and a few hundred of those were a
                // visible share of a run.
                auto lastChanged = std::chrono::steady_clock::now() - std::chrono::seconds(10);
                bool changedPending = false;
                const auto adopt_batch = [&](bool finalBatch) {
                    if (!mintedBatch.empty() || !consumedBatch.empty()) {
                        // The same two steps the mint bridge takes after a host
                        // answer: the spent crate leaves, the minted item arrives
                        // -- in that order, on the state thread. persistNow stays
                        // true (the shop purchase's choice): nothing here can post
                        // a deferred write, and the game is closed, so the write
                        // also puts the new items straight into inventory.txt.
                        host.run_on_state_thread([&]() {
                            host.state().remove_host_consumed(consumedBatch);
                            host.state().adopt_host_minted_items(mintedBatch);
                        });
                        mintedBatch.clear();
                        consumedBatch.clear();
                        changedPending = true;
                    }
                    const auto now = std::chrono::steady_clock::now();
                    if (changedPending && (finalBatch || now - lastChanged >= std::chrono::milliseconds(1500))) {
                        dispatcher.emit("inventory.changed");
                        lastChanged = now;
                        changedPending = false;
                    }
                };
                const auto progress = [&](std::size_t done, const std::string& name) {
                    json::Value event = json::Value::object();
                    event.set("done", static_cast<long long>(done));
                    event.set("total", static_cast<long long>(candidates.size()));
                    event.set("opened", openedCount);
                    event.set("name", name);
                    set_money_totals(event);
                    event.set("top", top_json());
                    dispatcher.emit("inventory.quick-open.progress", std::move(event));
                };
                const auto refuse = [&](const Candidate& candidate, const std::string& reason) {
                    ++failedCount;
                    json::Value failure = json::Value::object();
                    failure.set("name", candidate.name);
                    failure.set("reason", reason.empty() ? std::string("the host refused the request") : reason);
                    failures.push_back(std::move(failure));
                    if (reason.find("loot list") != std::string::npos ||
                        reason.find("not a container") != std::string::npos) {
                        refusedNames.insert(candidate.name);
                    }
                };
                // One opened container: priced, carded, queued for adoption.
                const auto take_opened = [&](const Candidate& candidate, const std::vector<InventoryItem>& minted) {
                    ++openedCount;
                    consumedBatch.push_back(candidate.dbItemId);
                    if (candidate.cents > 0) {
                        spentCents += candidate.cents;
                    } else {
                        ++unpricedCases;
                    }
                    for (const InventoryItem& item : minted) {
                        // Priced like a match drop: the lookup cache if it
                        // already knows this exact item, otherwise the local
                        // sheet. Gloves skip the sheet for the same reason the
                        // host's drop pricer does (see set_item_price_lookup).
                        InventoryRepository::RecentDrop drop;
                        drop.item = item;
                        drop.ownerSteamId = selfSteamId;
                        drop.ownerName = selfName;
                        drop.droppedAt = std::time(nullptr);
                        const InventoryPriceCache::Price price = prices.lookup(item);
                        if (price.known && price.cents > 0) {
                            drop.priceCents = price.cents;
                        } else if (item.itemName.find("Gloves") == std::string::npos &&
                                   item.itemName.find("Hand Wraps") == std::string::npos) {
                            drop.priceCents = pricing.local_cents(item);
                        }
                        if (drop.priceCents > 0) {
                            totalCents += drop.priceCents;
                        } else {
                            ++unpricedCount;
                        }
                        json::Value row = drop_json(drop, currency);
                        row.set("from", candidate.name);
                        if (insta.on && item.dbItemId > 0 && drop.priceCents > 0) {
                            const InventoryItemType type = effective_item_type(item);
                            // Vanilla knives count as skins here (11 Nov 2026), the
                            // same as the host's quick sell check.
                            const bool skin = type == InventoryItemType::Skin && !is_base_weapon(item) &&
                                              (!cs::is_vanilla_item_name(item.itemName) ||
                                               cs::is_vanilla_knife_name(item.itemName));
                            const bool sticker = type == InventoryItemType::Sticker;
                            bool sell = ((skin && insta.skins) || (sticker && insta.stickers)) &&
                                        insta.rarities.count(to_string(item.rarity)) != 0;
                            if (sell && insta.maxCents > 0 && drop.priceCents > insta.maxCents) {
                                sell = false;
                            }
                            if (sell && insta.keepStatTrak && item.statTrakCount >= 0) {
                                sell = false;
                            }
                            if (sell && insta.keepSouvenir && item.souvenir) {
                                sell = false;
                            }
                            if (sell && skin && insta.keepFloatUnder > 0.0 &&
                                static_cast<double>(item.floatValue) < insta.keepFloatUnder) {
                                sell = false;
                            }
                            if (sell) {
                                instaPicks.push_back(item.dbItemId);
                            }
                        }
                        // The live screen's leaderboard: kept sorted, dearest
                        // first, at most kTopPulls.
                        if (drop.priceCents > 0 &&
                            (topPulls.size() < kTopPulls || drop.priceCents > topPulls.back().first)) {
                            const auto at = std::find_if(topPulls.begin(), topPulls.end(), [&](const auto& entry) {
                                return entry.first < drop.priceCents;
                            });
                            topPulls.insert(at, {drop.priceCents, row});
                            if (topPulls.size() > kTopPulls) {
                                topPulls.pop_back();
                            }
                        }
                        opened.push_back(std::move(row));
                        mintedBatch.push_back(item);
                    }
                };

                // ---- one container: an older host, or a batch whose items need
                // their own reasons. False when the run has to stop.
                const auto open_one = [&](std::size_t index) -> bool {
                    const Candidate& candidate = candidates[index];
                    if (refusedNames.count(candidate.name) != 0) {
                        ++skippedRefused;
                        return true;
                    }
                    // The body the GC would have sent, already translated: the
                    // database id (the launcher holds it) and the name the host
                    // checks it against (M24), with this container's key.
                    std::string body = "uid=" + uids[index] + "\n";
                    body += "crate=" + std::to_string(candidate.dbItemId) + "\n";
                    body += "crate_name=" + candidate.name + "\n";

                    std::vector<std::string> lines;
                    std::string error;
                    if (!host.inventory().mint_request("mint_unbox", body, lines, error)) {
                        refuse(candidate, error);
                        if (++consecutiveFailures >= kStopAfterConsecutiveFailures) {
                            stopReason = "Stopped after " + std::to_string(consecutiveFailures) +
                                         " refusals in a row (" +
                                         (error.empty() ? std::string("no reason given") : error) + ").";
                            return false;
                        }
                        return true;
                    }
                    consecutiveFailures = 0;

                    std::vector<InventoryItem> minted;
                    for (const std::string& line : lines) {
                        InventoryItem item;
                        if (line.rfind("ITEM\t", 0) == 0 && InventoryManager::parse_service_item_line(line, item)) {
                            minted.push_back(std::move(item));
                        }
                    }
                    if (minted.empty()) {
                        // The host said ok and sent no item: a refusal for the
                        // report, but the crate IS consumed on the host, so it
                        // leaves the launcher too -- the next sync would drop it
                        // anyway, and a ghost case to click on helps nobody.
                        refuse(candidate, "the host opened it but returned no item");
                        consumedBatch.push_back(candidate.dbItemId);
                        return true;
                    }
                    take_opened(candidate, minted);
                    return true;
                };

                // ---- the run: batches of up to kMaxMintBatchUnboxes ----------
                //
                // 18 Oct 2026. One host request and one transaction per batch
                // (mint_unbox_batch) instead of one per container. A host that
                // does not know the action ("Unknown action." -- not yet
                // redeployed) switches the run to one container at a time.
                //
                // 19 Oct 2026: THE LIVE SCREEN SEES EVERY RUN UNFOLD. A batch
                // is sized to the run -- about kTargetUpdates batches whatever
                // its length (ten cases: one at a time; 1,800: ~60 a batch) --
                // and the screen is updated after each. A run of up to
                // kPacedUpTo containers is also paced to about kPacedRunMs in
                // all (each update held for the rest of its share), so a
                // player opening twenty cases watches them roll in instead of
                // seeing one finished board; a bigger run goes as fast as the
                // host allows.
                constexpr std::size_t kTargetUpdates = 30;
                constexpr std::size_t kPacedUpTo = 300;
                constexpr long long kPacedRunMs = 3000;
                const std::size_t batchSize = std::clamp<std::size_t>(
                    (candidates.size() + kTargetUpdates - 1) / kTargetUpdates, 1,
                    InventoryManager::kMaxMintBatchUnboxes);
                const std::size_t updates = (candidates.size() + batchSize - 1) / batchSize;
                const long long updateMs = candidates.size() <= kPacedUpTo && updates > 0
                    ? std::clamp<long long>(kPacedRunMs / static_cast<long long>(updates), 100, 350)
                    : 0;
                auto lastUpdate = std::chrono::steady_clock::now();
                std::size_t updatedAt = 0;
                const auto paced_progress = [&](std::size_t done, const std::string& name) {
                    if (updateMs > 0) {
                        const auto due = lastUpdate + std::chrono::milliseconds(updateMs);
                        const auto now = std::chrono::steady_clock::now();
                        if (now < due) {
                            std::this_thread::sleep_for(due - now);
                        }
                    }
                    progress(done, name);
                    lastUpdate = std::chrono::steady_clock::now();
                    updatedAt = done;
                };
                progress(0, candidates.empty() ? std::string() : candidates.front().name);

                bool batchSupported = true;
                std::size_t next = 0;
                while (next < candidates.size() && stopReason.empty()) {
                    if (!batchSupported) {
                        if (!open_one(next)) {
                            break;
                        }
                        ++next;
                        if (mintedBatch.size() >= kAdoptBatch) {
                            adopt_batch(false);
                        }
                        if (next - updatedAt >= batchSize && next < candidates.size()) {
                            paced_progress(next, candidates[next - 1].name);
                        }
                        continue;
                    }

                    std::vector<std::size_t> chunk;
                    const std::size_t chunkStart = next;
                    long long skippedHere = 0;
                    while (next < candidates.size() && chunk.size() < batchSize) {
                        if (refusedNames.count(candidates[next].name) != 0) {
                            ++skippedRefused;
                            ++skippedHere;
                        } else {
                            chunk.push_back(next);
                        }
                        ++next;
                    }
                    if (chunk.empty()) {
                        continue;
                    }

                    std::string body;
                    for (std::size_t index : chunk) {
                        body += "uid=" + uids[index] + "\n";
                        body += "crate=" + std::to_string(candidates[index].dbItemId) + "\n";
                        body += "crate_name=" + candidates[index].name + "\n";
                    }
                    std::vector<std::string> lines;
                    std::string error;
                    bool answered = host.inventory().mint_request("mint_unbox_batch", body, lines, error);
                    if (!answered && error.find("Unknown action") != std::string::npos) {
                        log_info("quick-open", "the host has no batched unbox yet; opening one at a time");
                        batchSupported = false;
                        next = chunkStart;  // start this chunk again, singly
                        skippedRefused -= skippedHere;  // ...which counts its skips again
                        continue;
                    }
                    if (!answered) {
                        // Once more, the same keys: a lost answer replays, and a
                        // host that refused says so again for the cost of a trip.
                        log_warn("quick-open", "a batch of " + std::to_string(chunk.size()) +
                                                   " was not answered (" + error + "); asking again");
                        lines.clear();
                        error.clear();
                        answered = host.inventory().mint_request("mint_unbox_batch", body, lines, error);
                    }
                    if (!answered) {
                        // One at a time for each container's own reason. Same
                        // keys again, so anything the host DID open replays.
                        log_warn("quick-open", "batch refused (" + error + "); opening those one at a time");
                        for (std::size_t index : chunk) {
                            if (!open_one(index)) {
                                break;
                            }
                        }
                        adopt_batch(false);
                        continue;
                    }
                    consecutiveFailures = 0;

                    // UNIT<TAB>uid<TAB>ok|refused<TAB>reason, then the ITEM lines.
                    std::unordered_map<std::string, std::pair<bool, std::string>> units;
                    std::unordered_map<std::string, InventoryItem> mintedByUid;
                    for (const std::string& line : lines) {
                        if (line.rfind("UNIT\t", 0) == 0) {
                            std::vector<std::string> parts;
                            std::size_t start = 0;
                            while (true) {
                                const std::size_t tab = line.find('\t', start);
                                parts.push_back(line.substr(start, tab == std::string::npos ? std::string::npos
                                                                                            : tab - start));
                                if (tab == std::string::npos) {
                                    break;
                                }
                                start = tab + 1;
                            }
                            if (parts.size() >= 3) {
                                std::string reason = parts.size() >= 4 ? parts[3] : std::string();
                                if (reason == "<empty>") {
                                    reason.clear();
                                }
                                units[parts[1]] = {parts[2] == "ok", reason};
                            }
                            continue;
                        }
                        InventoryItem item;
                        if (line.rfind("ITEM\t", 0) == 0 && InventoryManager::parse_service_item_line(line, item) &&
                            !item.clientUid.empty()) {
                            mintedByUid[item.clientUid] = std::move(item);
                        }
                    }
                    for (std::size_t index : chunk) {
                        const Candidate& candidate = candidates[index];
                        const auto unit = units.find(uids[index]);
                        if (unit == units.end()) {
                            // Not consumed as far as the launcher knows; the next
                            // sync settles it either way.
                            refuse(candidate, "the host did not answer for this container");
                            continue;
                        }
                        if (!unit->second.first) {
                            refuse(candidate, unit->second.second);
                            continue;
                        }
                        const auto item = mintedByUid.find(uids[index]);
                        if (item == mintedByUid.end()) {
                            refuse(candidate, "the host opened it but returned no item");
                            consumedBatch.push_back(candidate.dbItemId);
                            continue;
                        }
                        take_opened(candidate, {item->second});
                    }
                    adopt_batch(false);
                    if (next < candidates.size()) {
                        paced_progress(next, candidates[next - 1].name);
                    }
                }
                adopt_batch(true);
                paced_progress(candidates.size(), std::string());

                // ---- the insta filter (19 Oct 2026) -----------------------
                //
                // Everything it matched is quick sold through the auction
                // service, the same quote-then-sell the Quick sell dialog
                // does, in chunks the host accepts (quicksell_max_items,
                // 100 by default). Each chunk is quoted first and sold for
                // exactly that quote; anything the host will not take (too
                // cheap, no sheet price) simply stays in the inventory. An
                // item the player locked while the run went is left alone.
                json::Value instaJson;  // null when the filter was off
                std::string instaMessage;
                std::unordered_set<long long> instaSold;
                if (insta.on) {
                    std::vector<long long> picks;
                    {
                        const std::unordered_set<long long> wanted(instaPicks.begin(), instaPicks.end());
                        std::unordered_set<long long> lockedNow;
                        if (!wanted.empty()) {
                            host.run_on_state_thread([&]() {
                                for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                                    if (item.locked && item.dbItemId > 0 && wanted.count(item.dbItemId) != 0) {
                                        lockedNow.insert(item.dbItemId);
                                    }
                                }
                            });
                        }
                        for (long long id : instaPicks) {
                            if (lockedNow.count(id) == 0) {
                                picks.push_back(id);
                            }
                        }
                    }
                    long long payoutCents = 0;
                    long long soldValueCents = 0;
                    long long freshness = -1;
                    bool rateFloorHit = false;
                    std::string note;
                    const auto insta_json = [&](bool selling) {
                        json::Value out = json::Value::object();
                        out.set("selling", selling);
                        out.set("matched", static_cast<long long>(instaPicks.size()));
                        out.set("sold", static_cast<long long>(instaSold.size()));
                        out.set("kept", static_cast<long long>(instaPicks.size() - instaSold.size()));
                        out.set("payoutCents", payoutCents);
                        out.set("payout", format_currency_value(payoutCents, currency));
                        out.set("valueCents", soldValueCents);
                        out.set("value", format_currency_value(soldValueCents, currency));
                        out.set("freshnessPermille", freshness >= 0 ? json::Value(freshness) : json::Value());
                        out.set("rateFloorHit", rateFloorHit);
                        out.set("note", note);
                        return out;
                    };
                    const auto insta_progress = [&](bool selling) {
                        json::Value event = json::Value::object();
                        event.set("done", static_cast<long long>(candidates.size()));
                        event.set("total", static_cast<long long>(candidates.size()));
                        event.set("opened", openedCount);
                        event.set("name", std::string());
                        set_money_totals(event);
                        event.set("top", top_json());
                        event.set("insta", insta_json(selling));
                        dispatcher.emit("inventory.quick-open.progress", std::move(event));
                    };
                    if (!picks.empty()) {
                        insta_progress(true);
                    }
                    std::size_t chunkMax = 100;
                    std::size_t at = 0;
                    bool requoted = false;
                    int stillPriced = 0;  // 29 Dec 2026: kept because CSFloat has not answered yet
                    while (at < picks.size()) {
                        const std::size_t count = std::min(chunkMax, picks.size() - at);
                        json::Value ids = json::Value::array();
                        for (std::size_t i = 0; i < count; ++i) {
                            ids.push_back(picks[at + i]);
                        }
                        json::Value quoteParams = json::Value::object();
                        quoteParams.set("dbItemIds", std::move(ids));
                        AuctionClient client(host);
                        const AuctionClient::Reply quote = client.call("quicksell_quote", quoteParams);
                        if (!quote.ok) {
                            // "You can quick sell up to N items at a time." -- a host
                            // set lower than 100: the same items in smaller chunks.
                            const std::size_t upTo = quote.error.find("up to ");
                            if (upTo != std::string::npos) {
                                const long long most = std::atoll(quote.error.c_str() + upTo + 6);
                                if (most > 0 && static_cast<std::size_t>(most) < count) {
                                    chunkMax = static_cast<std::size_t>(most);
                                    continue;
                                }
                            }
                            note = quote.unavailable() ? std::string("this host has no quick sell")
                                 : quote.error.empty() ? std::string("the host refused the quote")
                                                       : quote.error;
                            break;
                        }
                        if (!quote.result["enabled"].as_bool(true)) {
                            note = "Quick sell is turned off right now.";
                            break;
                        }
                        // The sellable lines come dearest first at a rate that only
                        // falls, so those at or above the floor are a prefix of the
                        // quote and sell for exactly what it says.
                        std::vector<long long> sellIds;
                        long long expected = 0;
                        long long value = 0;
                        for (const json::Value& line : quote.result["items"].items()) {
                            if (!line["ok"].as_bool(false)) {
                                stillPriced += line["reason"].as_string() == PriceWait::kReason ? 1 : 0;
                                continue;
                            }
                            if (insta.minRateBp > 0 && line["rateBp"].as_integer(0) < insta.minRateBp) {
                                rateFloorHit = true;
                                continue;
                            }
                            sellIds.push_back(line["dbItemId"].as_integer(0));
                            expected += line["payoutCents"].as_integer(0);
                            value += line["valueCents"].as_integer(0);
                        }
                        if (sellIds.empty() || expected <= 0) {
                            at += count;
                            requoted = false;
                            if (rateFloorHit) {
                                break;
                            }
                            continue;
                        }
                        json::Value sellList = json::Value::array();
                        for (long long id : sellIds) {
                            sellList.push_back(id);
                        }
                        json::Value sellParams = json::Value::object();
                        sellParams.set("dbItemIds", std::move(sellList));
                        sellParams.set("expectedCents", expected);
                        const AuctionClient::Reply sale = client.call("quicksell_sell", sellParams);
                        if (!sale.ok) {
                            if (!requoted && sale.error.find("offer has changed") != std::string::npos) {
                                requoted = true;  // priced again, once
                                continue;
                            }
                            note = sale.error.empty() ? std::string("the host refused the sale") : sale.error;
                            break;
                        }
                        requoted = false;
                        std::vector<long long> soldNow;
                        for (const json::Value& id : sale.result["soldDbItemIds"].items()) {
                            if (id.as_integer(0) > 0) {
                                soldNow.push_back(id.as_integer(0));
                            }
                        }
                        if (soldNow.empty()) {
                            soldNow = sellIds;
                        }
                        instaSold.insert(soldNow.begin(), soldNow.end());
                        payoutCents += sale.result["totalCents"].as_integer(expected);
                        soldValueCents += value;
                        if (sale.result.has("freshnessPermille")) {
                            freshness = sale.result["freshnessPermille"].as_integer(0);
                        }
                        // Gone on the host; gone here, the way quicksell/sell does it.
                        host.run_on_state_thread([&]() { host.state().remove_host_consumed(soldNow); });
                        dispatcher.emit("inventory.changed");
                        dispatcher.emit("auction.changed");
                        at += count;
                        if (rateFloorHit) {
                            break;
                        }
                        if (at < picks.size()) {
                            insta_progress(true);
                        }
                    }
                    if (rateFloorHit && note.empty()) {
                        note = "Stopped selling: the quick sell rate fell below " +
                               std::to_string(insta.minRateBp / 100) + "%.";
                    }
                    if (stillPriced > 0 && note.empty()) {
                        note = "Some items were kept: their price is still being looked up.";
                    }
                    if (!note.empty()) {
                        log_warn("quick-open", "insta filter: " + note);
                    }
                    for (json::Value& row : opened) {
                        if (instaSold.count(row["id"].as_integer(0)) != 0) {
                            row.set("instaSold", true);
                        }
                    }
                    for (auto& entry : topPulls) {
                        if (instaSold.count(entry.second["id"].as_integer(0)) != 0) {
                            entry.second.set("instaSold", true);
                        }
                    }
                    instaJson = insta_json(false);
                    if (!instaSold.empty()) {
                        instaMessage = " Insta filter sold " +
                                       plural(static_cast<long long>(instaSold.size()), "item", "items") + " for " +
                                       format_currency_value(payoutCents, currency) + ".";
                    }
                    if (!picks.empty()) {
                        insta_progress(false);
                    }
                }

                std::string message = plural(openedCount, "container opened.", "containers opened.");
                if (failedCount > 0) {
                    message += " " + plural(failedCount, "was refused.", "were refused.");
                }
                if (skippedRefused > 0) {
                    message += " " + plural(skippedRefused, "copy of a refused container was skipped.",
                                            "copies of refused containers were skipped.");
                }
                if (!stopReason.empty()) {
                    message += " " + stopReason;
                }
                message += instaMessage;

                json::Value result = json::Value::object();
                result.set("scope", scope);
                result.set("count", static_cast<long long>(candidates.size()));
                result.set("kinds", kindsJson);
                result.set("skipped", skipped);
                result.set("opened", openedCount);
                result.set("failed", failedCount);
                result.set("skippedRefused", skippedRefused);
                result.set("stopped", !stopReason.empty());
                // The haul as one figure, and ONLY when every item has a
                // price: a partial total presented as a total is a wrong
                // number. Money crosses as a finished string, like every
                // money field here.
                const bool fullyPriced = openedCount > 0 && unpricedCount == 0;
                result.set("totalCents", fullyPriced ? json::Value(totalCents) : json::Value());
                result.set("total", fullyPriced ? json::Value(format_currency_value(totalCents, currency))
                                                : json::Value());
                set_money_totals(result);
                result.set("top", top_json());
                {
                    json::Value rows = json::Value::array();
                    for (json::Value& row : opened) {
                        rows.push_back(std::move(row));
                    }
                    result.set("items", std::move(rows));
                }
                result.set("insta", instaJson);
                result.set("failures", std::move(failures));
                result.set("message", message);
                result.set("finishedAt", static_cast<long long>(std::time(nullptr)));

                {
                    std::lock_guard<std::mutex> lock(quickOpen->mutex);
                    quickOpen->last = result;
                    quickOpen->running = false;
                }
                dispatcher.emit("inventory.quick-open.finished", std::move(result));
            }).detach();
        });
}

}  // namespace bridge
}  // namespace cs
