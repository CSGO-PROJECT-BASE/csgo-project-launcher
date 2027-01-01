// ---------------------------------------------------------------------------
// Trade-up contracts: "tradeup/...", and what a container holds ("shop/contents").
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "item_json.hpp"
#include "csgo_project/rare_special_items.hpp"

namespace cs {
namespace bridge {

// Registers the commands for trade-up contracts.
void register_tradeup_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    InventoryPricing& pricing = context.pricing;
    InventoryPriceCache& prices = context.prices;
    ItemImageResolver& images = context.images;
    const auto stickers_json = make_stickers_json(pricing, images);
    const auto drop_json = make_drop_json(images);

    // -- trade-up contracts (8 Oct 2026) -------------------------------------
    //
    // The in-game contract, from the launcher: pick ten skins of one rarity
    // (or five Coverts for this project's red contract), see what can come
    // out and with what chance, and run it -- or hand a whole rarity to the
    // auto trade-up and let it fill contracts for you.
    //
    // THE HOST RUNS EVERY CONTRACT, through the same `mint_tradeup` request
    // the game sends over the mint bridge: `uid=`, then `input=<db id>` and
    // `input_name=` per item, which the host proves against the database
    // (ownership, liveness, trade lock, storage unit, pending trade) before
    // GcMint::Engine::TradeUp judges and rolls it. Nothing new on the host.
    //
    // What the host does NOT do is preview, so the preview is computed here
    // from the same items_game.txt the host rolls against (TradeUpSchema,
    // csgo_project/tradeup.hpp): the GC's rarity arithmetic, its
    // sorted-first collection rule, its collection weighting and its wear
    // formula. A contract the preview calls legal is one the host will run;
    // when the two ever disagree, the host's refusal is shown verbatim.
    //
    // Player build: every player gets this. Only the schema's load is lazy --
    // it is a 6 MB parse, done once on first use, on a background worker.
    static TradeUpSchema tradeUpSchema;
    const auto tradeup_schema_ready = [](std::string& errorOut) -> bool {
        if (tradeUpSchema.loaded()) {
            return true;
        }
        std::filesystem::path itemsGame = module_directory() / "assets" / "gc" / "items_game.txt";
        std::error_code ec;
        if (!std::filesystem::is_regular_file(itemsGame, ec)) {
            itemsGame = module_directory().parent_path() / "assets" / "gc" / "items_game.txt";
        }
        if (!std::filesystem::is_regular_file(itemsGame, ec)) {
            // The game's own copy, as the 3D preview falls back to.
            const GameLaunchSettings settings = GameLaunchSettings::load();
            if (!settings.executablePath.empty()) {
                itemsGame = std::filesystem::path(utf8_to_wide(settings.executablePath)).parent_path() /
                            "csgo" / "scripts" / "items" / "items_game.txt";
            }
        }
        return tradeUpSchema.load(itemsGame, errorOut);
    };

    // An inventory item as the contract sees it. False when the item is not
    // a painted weapon at all (a case, a sticker, a vanilla knife...).
    const auto tradeup_input_for = [](const InventoryItem& item, TradeUpInput& out) -> bool {
        if (effective_item_type(item) != InventoryItemType::Skin || cs::is_vanilla_item_name(item.itemName) ||
            is_base_weapon(item)) {
            return false;
        }
        GcItemAttributes attributes;
        if (!gc_attributes_from_item(item, attributes, nullptr)) {
            return false;
        }
        out = TradeUpInput{};
        out.localId = item.itemId;
        out.dbItemId = item.dbItemId;
        out.name = item.itemName;
        out.defIndex = attributes.defIndex;
        out.paintKit = attributes.paintKit;
        out.wear = item.floatValue;
        out.statTrak = item.statTrakCount >= 0;
        out.souvenir = item.souvenir;
        // Knives and gloves: the launcher's gold tier, or the star the game
        // puts on their names. Never an input (the GC refuses them as rare
        // specials), and never a candidate for the standard contract either.
        out.rareSpecial = item.rarity == RarityTier::Extraordinary || item.itemName.rfind("\xE2\x98\x85", 0) == 0 ||
                          item.collectionName == "Knives & Gloves";
        return true;
    };

    // The catalog's name for a set key ("set_community_2" -> "The Phoenix
    // Collection"), by MAJORITY VOTE over the members the catalog knows.
    // Not the first member: this build's items_game puts M4A4 | Howl at the
    // top of every collection (40 sets), so "first member's collection"
    // named every set The Huntsman Collection (9 Oct 2026). Cached: the
    // members walk is the only cost, and the answer never changes.
    const auto tradeup_collection_name = [](const std::string& setKey) -> std::string {
        static std::mutex namesMutex;
        static std::unordered_map<std::string, std::string> names;
        {
            std::lock_guard<std::mutex> lock(namesMutex);
            const auto found = names.find(setKey);
            if (found != names.end()) {
                return found->second;
            }
        }
        std::string name;
        if (const TradeUpSchema::ItemSet* set = tradeUpSchema.item_set(setKey)) {
            std::map<std::string, int> votes;
            std::vector<std::string> order;  // first seen wins a tie
            for (const TradeUpSchema::SetItem& member : set->items) {
                GcItemAttributes attributes;
                attributes.defIndex = member.defIndex;
                attributes.paintKit = member.paintKit;
                attributes.quality = 4;
                InventoryItem item;
                if (gc_item_from_attributes(attributes, item, nullptr) && !item.collectionName.empty()) {
                    if (votes[item.collectionName]++ == 0) {
                        order.push_back(item.collectionName);
                    }
                }
            }
            int best = 0;
            for (const std::string& candidate : order) {
                if (votes[candidate] > best) {
                    best = votes[candidate];
                    name = candidate;
                }
            }
        }
        if (name.empty()) {
            name = setKey;
        }
        std::lock_guard<std::mutex> lock(namesMutex);
        names[setKey] = name;
        return name;
    };

    // One outcome as the page draws it: the catalog's row for (def, kit),
    // carrying the float the contract would give it, priced off the sheet at
    // that wear. Returns false for a (def, kit) the catalog has no name for
    // -- the GC could still roll it, so the caller keeps the chance under
    // an "unnamed" row rather than dropping it.
    const auto tradeup_outcome_json = [&images, &pricing](const TradeUpOutcome& outcome, bool statTrak,
                                                          const CurrencyDefinition& currency,
                                                          json::Value& rowOut) -> bool {
        GcItemAttributes attributes;
        attributes.defIndex = outcome.defIndex;
        attributes.paintKit = outcome.paintKit;
        attributes.wear = outcome.wear;
        attributes.quality = statTrak ? 9 : 4;
        attributes.killEaterCount = statTrak ? 0 : -1;
        InventoryItem item;
        if (!gc_item_from_attributes(attributes, item, nullptr)) {
            return false;
        }
        item.floatValue = outcome.wear;
        item.statTrakCount = statTrak ? 0 : -1;
        images.remember(item);
        rowOut = json::Value::object();
        rowOut.set("name", item.itemName);
        rowOut.set("artKey", ItemImageResolver::cache_key(item));
        rowOut.set("rarity", std::string(tradeup_rarity_name(outcome.rarity)));
        rowOut.set("statTrak", statTrak);
        rowOut.set("collection", outcome.collection);
        rowOut.set("collectionName", item.collectionName);
        rowOut.set("chance", outcome.chance);
        rowOut.set("floatValue", static_cast<double>(outcome.wear));
        rowOut.set("wear", std::string(wear_name_for_float(outcome.wear)));
        const long long cents = pricing.local_cents(item);
        rowOut.set("priceCents", cents > 0 ? json::Value(cents) : json::Value());
        rowOut.set("price", cents > 0 ? json::Value(format_currency_value(cents, currency)) : json::Value());
        return true;
    };

    // The price the page shows for an input: the lookup cache when it has
    // finished, otherwise the local sheet, otherwise nothing.
    const auto tradeup_input_cents = [&prices, &pricing](const InventoryItem& item) -> long long {
        const InventoryPriceCache::Price price = prices.lookup(item);
        if (price.known && price.cents > 0) {
            return price.cents;
        }
        return pricing.local_cents(item);
    };

    // ---- worth keeping (12 Oct 2026) -------------------------------------
    //
    // The trade-up picker shows which skins are equipped and which are good
    // floats, so nobody feeds a skin they use or a rare float into a
    // contract by mistake. These are the launcher's rules for "good float";
    // the page only draws the mark.
    //
    // "best": within the lowest 1% of what this skin can ever roll (its own
    // wear_remap range, so a skin whose floats start at 0.06 still gets one).
    // "low": low for its wear name, at the marks traders go by -- Factory New
    // under 0.01, Minimal Wear under 0.08, Field-Tested under 0.16, Well-Worn
    // under 0.39, Battle-Scarred under 0.46. "" for everything else.
    const auto tradeup_float_note = [](const TradeUpInput& input) -> std::string {
        const float value = input.wear;
        if (const TradeUpSchema::PaintKit* kit = tradeUpSchema.paint_kit(input.paintKit)) {
            const float span = kit->maxWear - kit->minWear;
            if (span > 0.0F && value <= kit->minWear + span * 0.01F) {
                return "best";
            }
        }
        const float mark = value < 0.07F   ? 0.01F
                           : value < 0.15F ? 0.08F
                           : value < 0.38F ? 0.16F
                           : value < 0.45F ? 0.39F
                                           : 0.46F;
        return value < mark ? "low" : "";
    };

    // Equipped for either side, a premium pattern, or a good float: the
    // skins Fill cheapest and the auto trade-up leave alone unless told to.
    // (Float medals are the host's to decide and are added on the page.)
    const auto tradeup_worth_keeping = [&pricing, tradeup_float_note](const InventoryItem& item,
                                                                      const TradeUpInput& input) -> bool {
        return cs::is_equipped_for_team(item, cs::kLoadoutTeamT) ||
               cs::is_equipped_for_team(item, cs::kLoadoutTeamCT) || pricing.pattern_tier(item) > 0 ||
               !tradeup_float_note(input).empty();
    };

    /**
     * What a container can drop (22 Oct 2026): the shop's hover card. Read
     * from the same items_game.txt (and unusual_loot_lists.txt beside it)
     * the host rolls cases from, so the card lists exactly what an unbox can
     * produce: the case's grades, and its rare special items (the knives or
     * gloves) apart. Each item as the catalog names it, with its picture.
     * Cached per container; the answer never changes while the launcher runs.
     */
    dispatcher.register_command("shop/contents", Thread::Background,
        [&host, &images, tradeup_schema_ready](const json::Value& params, Responder responder) {
            const std::string name = params["name"].as_string_or("");
            const cs::ItemCatalogEntry* container =
                name.empty() ? nullptr
                             : host.state().find_catalog_entry_by_name(name, ClientState::CatalogFilter::ContainersOnly);
            if (container == nullptr) {
                responder.fail("That is not a container the launcher knows.");
                return;
            }
            static std::mutex contentsMutex;
            static std::unordered_map<int, json::Value> contentsCache;
            {
                std::lock_guard<std::mutex> lock(contentsMutex);
                const auto cached = contentsCache.find(container->defIndex);
                if (cached != contentsCache.end()) {
                    responder.ok(cached->second);
                    return;
                }
            }
            std::string schemaError;
            if (!tradeup_schema_ready(schemaError)) {
                responder.fail("The item schema could not be read: " + schemaError);
                return;
            }
            json::Value list = json::Value::array();
            json::Value rare = json::Value::array();
            std::unordered_set<std::string> seen;
            bool golds = false;
            std::set<int> otherGrades;
            for (const TradeUpSchema::ContainerDrop& drop : tradeUpSchema.container_contents(container->defIndex)) {
                if (drop.grade == 99) {
                    golds = true;
                } else if (drop.defIndex != 0) {
                    otherGrades.insert(tradeUpSchema.painted_rarity(drop.defIndex, drop.kitId));
                }
                if (drop.defIndex == 0) {
                    continue;  // a flag in the list, or an item this schema does not define
                }
                GcItemAttributes attributes;
                attributes.defIndex = drop.defIndex;
                if (drop.item == "sticker" || drop.item == "spray" || drop.item == "patch") {
                    if (drop.kitId == 0) {
                        continue;
                    }
                    attributes.stickerSlots[0] = drop.kitId;
                } else {
                    attributes.paintKit = drop.kitId;
                }
                InventoryItem item;
                if (!gc_item_from_attributes(attributes, item, nullptr) || item.itemName.empty() ||
                    !seen.insert(item.itemName).second) {
                    continue;  // Doppler phases share one catalog name: listed once
                }
                images.remember(item);
                json::Value row = json::Value::object();
                row.set("name", item.itemName);
                const char* gradeName = drop.grade >= 1 && drop.grade <= 7 ? tradeup_rarity_name(drop.grade) : "";
                row.set("rarity", drop.grade == 99 || *gradeName == '\0' ? to_string(item.rarity) : std::string(gradeName));
                row.set("artKey", ItemImageResolver::cache_key(item));
                (drop.grade == 99 ? rare : list).push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("name", std::string(container->name));
            result.set("items", std::move(list));
            result.set("rare", std::move(rare));
            result.set("rareChance", golds ? json::Value(rare_special_chance(otherGrades)) : json::Value());
            {
                std::lock_guard<std::mutex> lock(contentsMutex);
                contentsCache[container->defIndex] = result;
            }
            responder.ok(std::move(result));
        });

    /**
     * Everything the signed-in player could put in a contract, and why the
     * rest cannot go in. `mode` is "standard" (ten, Consumer..Classified) or
     * "red" (five Coverts). Every painted weapon is listed, eligible or not,
     * with `reason` on the ones left out, so the picker can grey rather than
     * hide -- "where did my AWP go" is a worse question than "why is it
     * greyed".
     */
    dispatcher.register_command("tradeup/eligible", Thread::Background,
        [&host, &game, tradeup_schema_ready, tradeup_input_for, tradeup_collection_name, tradeup_input_cents,
         &images, &pricing, stickers_json, tradeup_float_note](const json::Value& params, Responder responder) {
            std::string schemaError;
            if (!tradeup_schema_ready(schemaError)) {
                responder.fail("The item schema could not be read: " + schemaError);
                return;
            }
            const bool red = params["mode"].as_string_or("standard") == "red";
            const CurrencyDefinition& currency = display_currency();
            const std::time_t now = std::time(nullptr);

            std::vector<InventoryItem> inventory;
            bool signedIn = false;
            host.run_on_state_thread([&]() {
                signedIn = host.state().current_player() != nullptr;
                inventory = host.state().sorted_inventory(InventorySort::MostRecent);
            });
            json::Value payload = json::Value::object();
            payload.set("signedIn", signedIn);
            payload.set("mode", std::string(red ? "red" : "standard"));
            payload.set("gameRunning", game.running());

            json::Value rows = json::Value::array();
            long long eligibleCount = 0;
            for (const InventoryItem& item : inventory) {
                TradeUpInput input;
                if (!tradeup_input_for(item, input)) {
                    continue;
                }
                const int rarity = tradeUpSchema.painted_rarity(input.defIndex, input.paintKit);
                const std::string collection = tradeUpSchema.collection_for(input.defIndex, input.paintKit);
                std::string reason;
                if (input.rareSpecial) {
                    reason = "knife";
                } else if (input.souvenir) {
                    reason = "souvenir";
                } else if (input.paintKit == 0 || rarity == 0) {
                    reason = "unknown";
                } else if (red ? rarity != kTradeUpRarityAncient
                               : (rarity < kTradeUpRarityCommon || rarity > kTradeUpRarityLegendary)) {
                    reason = red ? "notCovert" : (rarity == kTradeUpRarityAncient ? "covert" : "unknown");
                } else if (collection.empty()) {
                    reason = "noCollection";
                } else if (is_stored_in_unit(item)) {
                    reason = "stored";
                } else if (item.locked) {
                    reason = "locked";
                } else if (item.tradeLockUntil > static_cast<std::time_t>(now)) {
                    reason = "tradeLocked";
                } else if (item.dbItemId <= 0) {
                    reason = "unbacked";
                }
                // Its collection has nothing a tier up (AK-47 | Jet Set, the
                // top of a map collection...). The GC would take it -- it only
                // adds weight to the OTHER inputs' collections -- but a
                // contract it cannot come out of is not one anybody meant to
                // put it in, so it is NOT eligible (9 Oct 2026, as asked).
                // A Covert whose case has no knives or gloves (the Genesis Case,
                // the map collections) is the same thing in the Covert contract.
                const bool noOutcome =
                    reason.empty() &&
                    (red ? tradeUpSchema.gold_collection_for(input.defIndex, input.paintKit).empty()
                         : !tradeUpSchema.has_outcome(input.defIndex, input.paintKit, rarity + 1));
                if (noOutcome) {
                    reason = "noOutcome";
                }

                images.remember(item);
                json::Value row = json::Value::object();
                row.set("id", item.itemId);
                row.set("dbItemId", item.dbItemId);
                row.set("name", item.itemName);
                row.set("artKey", ItemImageResolver::cache_key(item));
                row.set("rarity", rarity > 0 ? std::string(tradeup_rarity_name(rarity)) : to_string(item.rarity));
                row.set("rarityValue", rarity);
                row.set("statTrak", input.statTrak);
                row.set("souvenir", input.souvenir);
                row.set("floatValue", static_cast<double>(item.floatValue));
                row.set("wear", std::string(wear_name_for_float(item.floatValue)));
                row.set("collection", collection);
                row.set("collectionName", collection.empty() ? item.collectionName : tradeup_collection_name(collection));
                const long long cents = tradeup_input_cents(item);
                row.set("priceCents", cents > 0 ? json::Value(cents) : json::Value());
                row.set("price", cents > 0 ? json::Value(format_currency_value(cents, currency)) : json::Value());
                row.set("eligible", reason.empty());
                row.set("reason", reason);
                row.set("noOutcome", noOutcome);
                // 12 Oct 2026: what the inventory card shows, so the picker
                // says which skins are equipped, which are good floats, rare
                // patterns, stickered or name-tagged -- before they go in.
                {
                    json::Value equipped = json::Value::array();
                    if (cs::is_equipped_for_team(item, cs::kLoadoutTeamT)) {
                        equipped.push_back(json::Value(std::string("T")));
                    }
                    if (cs::is_equipped_for_team(item, cs::kLoadoutTeamCT)) {
                        equipped.push_back(json::Value(std::string("CT")));
                    }
                    row.set("equipped", std::move(equipped));
                }
                row.set("statTrakKills", item.statTrakCount >= 0 ? item.statTrakCount : 0);
                row.set("nameTag", item.nameTag);
                row.set("pattern", item.paintSeed > 0 ? item.paintSeed : (item.itemId % 1000) + 1);
                {
                    // 8 Nov 2026: every pattern skin in pattern_tiers.tsv, not only blue gems,
                    // and what the special version is called, for the badge's hover text.
                    const InventoryPricing::PatternTier patternTier = pricing.pattern_tier_info(item);
                    row.set("patternTier", patternTier.tier);
                    row.set("patternLabel", patternTier.label);
                }
                row.set("stickers", stickers_json(item));
                row.set("floatNote", tradeup_float_note(input));
                if (reason.empty()) {
                    ++eligibleCount;
                }
                rows.push_back(std::move(row));
            }
            payload.set("items", std::move(rows));
            payload.set("eligible", eligibleCount);
            payload.set("currency", currency.code);
            responder.ok(std::move(payload));
        });

    /**
     * The outcome table for a set of picked items (by local id): is this a
     * legal contract, and if so what can come out, with what chance, at what
     * float. Pure computation against the schema; nothing is sent anywhere.
     */
    dispatcher.register_command("tradeup/preview", Thread::Background,
        [&host, tradeup_schema_ready, tradeup_input_for, tradeup_collection_name, tradeup_outcome_json,
         tradeup_input_cents](const json::Value& params, Responder responder) {
            std::string schemaError;
            if (!tradeup_schema_ready(schemaError)) {
                responder.fail("The item schema could not be read: " + schemaError);
                return;
            }
            std::vector<int> ids;
            for (const json::Value& id : params["itemIds"].items()) {
                ids.push_back(static_cast<int>(id.as_integer(0)));
            }
            std::vector<TradeUpInput> inputs;
            long long inputsCents = 0;
            bool inputsPriced = true;
            host.run_on_state_thread([&]() {
                for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                    if (std::find(ids.begin(), ids.end(), item.itemId) == ids.end()) {
                        continue;
                    }
                    TradeUpInput input;
                    if (tradeup_input_for(item, input)) {
                        inputs.push_back(input);
                        const long long cents = tradeup_input_cents(item);
                        if (cents > 0) {
                            inputsCents += cents;
                        } else {
                            inputsPriced = false;
                        }
                    }
                }
            });
            const CurrencyDefinition& currency = display_currency();
            const TradeUpPreview preview = preview_tradeup(tradeUpSchema, inputs);

            json::Value payload = json::Value::object();
            payload.set("valid", preview.valid);
            payload.set("problem", preview.problem);
            payload.set("red", preview.red);
            payload.set("count", static_cast<long long>(inputs.size()));
            payload.set("inputRarity", preview.inputRarity > 0 ? std::string(tradeup_rarity_name(preview.inputRarity))
                                                               : std::string());
            payload.set("outputRarity", preview.outputRarity > 0 ? std::string(tradeup_rarity_name(preview.outputRarity))
                                                                 : std::string());
            payload.set("statTrak", preview.statTrak);
            payload.set("averageWear", static_cast<double>(preview.averageWear));
            payload.set("inputsCents", inputsPriced && !inputs.empty() ? json::Value(inputsCents) : json::Value());
            payload.set("inputs", inputsPriced && !inputs.empty()
                                      ? json::Value(format_currency_value(inputsCents, currency))
                                      : json::Value());

            json::Value collections = json::Value::array();
            for (const auto& [key, count] : preview.collectionCounts) {
                json::Value row = json::Value::object();
                row.set("key", key);
                row.set("name", tradeup_collection_name(key));
                row.set("count", static_cast<long long>(count));
                const auto chance = preview.redCollections.find(key);
                row.set("chance", chance != preview.redCollections.end() ? json::Value(chance->second) : json::Value());
                collections.push_back(std::move(row));
            }
            payload.set("collections", std::move(collections));

            json::Value outcomes = json::Value::array();
            double expected = 0.0;
            bool allPriced = !preview.outcomes.empty();
            double unnamedChance = 0.0;
            for (const TradeUpOutcome& outcome : preview.outcomes) {
                json::Value row;
                if (!tradeup_outcome_json(outcome, preview.statTrak, currency, row)) {
                    unnamedChance += outcome.chance;
                    allPriced = false;
                    continue;
                }
                if (row["priceCents"].is_number()) {
                    expected += outcome.chance * row["priceCents"].as_number(0.0);
                } else {
                    allPriced = false;
                }
                outcomes.push_back(std::move(row));
            }
            payload.set("outcomes", std::move(outcomes));
            payload.set("unnamedChance", unnamedChance);
            const long long expectedCents = static_cast<long long>(std::llround(expected));
            payload.set("expectedCents", allPriced ? json::Value(expectedCents) : json::Value());
            payload.set("expected", allPriced ? json::Value(format_currency_value(expectedCents, currency))
                                              : json::Value());
            responder.ok(std::move(payload));
        });

    struct TradeUpRunOutcome {
        bool ok = false;
        std::string error;
        json::Value row;  // the output, as a drop_json row with `from`
    };
    // 18 Oct 2026: the request lines of one contract, shared by the single
    // request and the batched one (where `contract=<uid>` opens each group).
    const auto contract_input_lines = [](const std::vector<TradeUpInput>& inputs) {
        std::string lines;
        for (const TradeUpInput& input : inputs) {
            lines += "input=" + std::to_string(input.dbItemId) + "\n";
            lines += "input_name=" + input.name + "\n";
        }
        return lines;
    };
    // The results-card row for a contract's output, priced like a match drop.
    const auto contract_row = [&host, &prices, &pricing, drop_json, tradeup_collection_name](
                                  const InventoryItem& output, std::size_t inputCount, const TradeUpPreview& preview,
                                  const CurrencyDefinition& currency) -> json::Value {
        // "10x Mil-Spec · The Phoenix Collection x4, The Prisma Collection x6"
        std::string from = std::to_string(inputCount) + "x " +
                           (preview.red ? std::string("Covert") : std::string(tradeup_rarity_name(preview.inputRarity)));
        std::string parts;
        for (const auto& [key, count] : preview.collectionCounts) {
            parts += (parts.empty() ? "" : ", ") + tradeup_collection_name(key) + " x" + std::to_string(count);
        }
        if (!parts.empty()) {
            from += " \xC2\xB7 " + parts;
        }
        InventoryRepository::RecentDrop drop;
        drop.item = output;
        drop.ownerSteamId = host.inventory().status().steamId64;
        drop.ownerName = host.inventory().status().steamPersonaName;
        drop.droppedAt = std::time(nullptr);
        const InventoryPriceCache::Price price = prices.lookup(drop.item);
        if (price.known && price.cents > 0) {
            drop.priceCents = price.cents;
        } else if (drop.item.itemName.find("Gloves") == std::string::npos &&
                   drop.item.itemName.find("Hand Wraps") == std::string::npos) {
            drop.priceCents = pricing.local_cents(drop.item);
        }
        json::Value row = drop_json(drop, currency);
        row.set("from", from);
        return row;
    };
    // One contract, by local ids, from the composer. The body the GC would
    // have sent, already translated: db ids and names, one fresh idempotency
    // key. The answer is adopted the way the mint bridge adopts it (the
    // inputs leave, the output arrives), and returned as a results-card row.
    const auto run_contract = [&host, &dispatcher, contract_input_lines, contract_row](
                                  const std::vector<TradeUpInput>& inputs, const TradeUpPreview& preview,
                                  const CurrencyDefinition& currency, bool emitChanged) -> TradeUpRunOutcome {
        TradeUpRunOutcome result;
        const std::string body = "uid=" + generate_client_uid() + "\n" + contract_input_lines(inputs);
        std::vector<long long> consumed;
        for (const TradeUpInput& input : inputs) {
            consumed.push_back(input.dbItemId);
        }
        std::vector<std::string> lines;
        if (!host.inventory().mint_request("mint_tradeup", body, lines, result.error)) {
            if (result.error.empty()) {
                result.error = "the host refused the contract";
            }
            return result;
        }
        std::vector<InventoryItem> minted;
        for (const std::string& line : lines) {
            InventoryItem item;
            if (line.rfind("ITEM\t", 0) == 0 && InventoryManager::parse_service_item_line(line, item)) {
                minted.push_back(std::move(item));
            }
        }
        host.run_on_state_thread([&]() {
            host.state().remove_host_consumed(consumed);
            if (!minted.empty()) {
                host.state().adopt_host_minted_items(minted);
            }
        });
        if (emitChanged) {
            dispatcher.emit("inventory.changed");
        }
        if (minted.empty()) {
            result.error = "the host ran the contract but returned no item";
            return result;
        }
        result.row = contract_row(minted.front(), inputs.size(), preview, currency);
        result.ok = true;
        return result;
    };

    /**
     * Runs ONE contract from the composer. Refused with the preview's reason
     * before anything is sent when the picks are not a legal contract, and
     * with the host's reason verbatim when it refuses (a pending trade, say,
     * which only the host knows).
     */
    dispatcher.register_command("tradeup/run", Thread::Background,
        [&host, &game, tradeup_schema_ready, tradeup_input_for, run_contract](const json::Value& params,
                                                                              Responder responder) {
            std::string schemaError;
            if (!tradeup_schema_ready(schemaError)) {
                responder.fail("The item schema could not be read: " + schemaError);
                return;
            }
            if (game.running()) {
                responder.fail("Close the game first. Trade-ups from the launcher work on its copy of "
                               "your inventory, and a running game holds its own.");
                return;
            }
            std::vector<int> ids;
            for (const json::Value& id : params["itemIds"].items()) {
                ids.push_back(static_cast<int>(id.as_integer(0)));
            }
            std::vector<TradeUpInput> inputs;
            host.run_on_state_thread([&]() {
                for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                    if (std::find(ids.begin(), ids.end(), item.itemId) == ids.end()) {
                        continue;
                    }
                    TradeUpInput input;
                    if (tradeup_input_for(item, input) && !is_stored_in_unit(item) && !item.locked &&
                        item.dbItemId > 0) {
                        inputs.push_back(input);
                    }
                }
            });
            if (inputs.size() != ids.size()) {
                responder.fail("One of those items is no longer available (locked, stored, or gone).");
                return;
            }
            const TradeUpPreview preview = preview_tradeup(tradeUpSchema, inputs);
            if (!preview.valid) {
                responder.fail(preview.problem.empty() ? "That is not a legal contract." : preview.problem);
                return;
            }
            const TradeUpRunOutcome outcome = run_contract(inputs, preview, display_currency(), true);
            if (!outcome.ok) {
                responder.fail(outcome.error);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("item", outcome.row);
            payload.set("message", outcome.row["name"].as_string() + " came out of the contract.");
            responder.ok(std::move(payload));
        });

    /**
     * The auto trade-up: every eligible item of one rarity (and StatTrak-ness),
     * grouped into contracts, run one after another on the launcher's own
     * thread -- the quick-open shape, because the page's native call gets 15
     * seconds and a rarity's worth of contracts takes longer.
     *
     *   mode      "standard" | "red"
     *   rarity    1..5 for standard (ignored for red)
     *   statTrak  "no" | "yes" | "both"  (both: two separate runs' worth)
     *   grouping  "price" (cheapest first, the dearest are the leftovers)
     *             "collection" (fill from one collection at a time)
     *             "float" (lowest float first)
     *             "order" (as the grid shows them)
     *   max       only items priced at or under this, in `currency` (0 = no
     *             limit); an unpriced item is kept out when a limit is set
     *   dryRun    the plan only
     *   status    where a run is up to, and the last finished result
     *
     * Items whose collection has nothing a tier up are left out: on their own
     * they would make a contract the host refuses, and with others they only
     * dilute. The composer refuses them too (9 Oct 2026).
     */
    struct TradeUpAutoState {
        std::mutex mutex;
        bool running = false;
        json::Value last;
    };
    const auto tradeUpAuto = std::make_shared<TradeUpAutoState>();
    dispatcher.register_command("tradeup/auto", Thread::Background,
        [&host, &dispatcher, &game, tradeup_schema_ready, tradeup_input_for, tradeup_input_cents,
         tradeup_collection_name, run_contract, contract_input_lines, contract_row, tradeUpAuto,
         tradeup_worth_keeping](const json::Value& params, Responder responder) {
            if (params["status"].as_bool(false)) {
                json::Value payload = json::Value::object();
                std::lock_guard<std::mutex> lock(tradeUpAuto->mutex);
                payload.set("running", tradeUpAuto->running);
                payload.set("last", tradeUpAuto->last);
                payload.set("message", std::string());
                responder.ok(std::move(payload));
                return;
            }
            std::string schemaError;
            if (!tradeup_schema_ready(schemaError)) {
                responder.fail("The item schema could not be read: " + schemaError);
                return;
            }
            const bool red = params["mode"].as_string_or("standard") == "red";
            const int rarity = red ? kTradeUpRarityAncient : static_cast<int>(params["rarity"].as_integer(0));
            const std::string statTrakMode = params["statTrak"].as_string_or("no");
            const std::string grouping = params["grouping"].as_string_or("price");
            // "Only items under": typed in the display currency, like Clear
            // under; converted here, so the page does no money arithmetic.
            long long maxCents = 0;
            {
                const double max = params["max"].as_number(0.0);
                const CurrencyDefinition* unit = find_currency(trim_copy(params["currency"].as_string()));
                if (!unit) {
                    unit = &display_currency();
                }
                if (max > 0.0 && unit->rateFromUsd > 0.0) {
                    maxCents = static_cast<long long>(std::llround((max / unit->rateFromUsd) * 100.0));
                }
            }
            const bool dryRun = params["dryRun"].as_bool(false);
            // 12 Oct 2026: equipped skins, premium patterns and good floats
            // stay out of an auto run unless the player ticks them in.
            const bool includeKept = params["includeKept"].as_bool(false);
            if (!red && (rarity < kTradeUpRarityCommon || rarity > kTradeUpRarityLegendary)) {
                responder.fail("Pick a rarity from Consumer to Classified.");
                return;
            }
            if (statTrakMode != "no" && statTrakMode != "yes" && statTrakMode != "both") {
                responder.fail("StatTrak: no, yes or both.");
                return;
            }
            if (grouping != "price" && grouping != "collection" && grouping != "float" && grouping != "order") {
                responder.fail("Group by price, collection, float or order.");
                return;
            }
            if (!dryRun && game.running()) {
                responder.fail("Close the game first. Trade-ups from the launcher work on its copy of "
                               "your inventory, and a running game holds its own.");
                return;
            }

            // The pool: strictly eligible, of this rarity, with an outcome.
            struct Pick {
                TradeUpInput input;
                long long cents = 0;  // 0 = unpriced
                std::string collection;
                std::size_t order = 0;
            };
            std::vector<Pick> pool;
            int skippedNoOutcome = 0;
            int skippedUnpriced = 0;
            int skippedOverLimit = 0;
            int skippedKept = 0;
            const std::time_t now = std::time(nullptr);
            host.run_on_state_thread([&]() {
                std::size_t order = 0;
                for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                    TradeUpInput input;
                    if (!tradeup_input_for(item, input) || input.rareSpecial || input.souvenir || input.paintKit == 0) {
                        continue;
                    }
                    if (is_stored_in_unit(item) || item.locked || item.tradeLockUntil > now || item.dbItemId <= 0) {
                        continue;
                    }
                    if (tradeUpSchema.painted_rarity(input.defIndex, input.paintKit) != rarity) {
                        continue;
                    }
                    if ((statTrakMode == "no" && input.statTrak) || (statTrakMode == "yes" && !input.statTrak)) {
                        continue;
                    }
                    const std::string collection = tradeUpSchema.collection_for(input.defIndex, input.paintKit);
                    if (collection.empty()) {
                        continue;
                    }
                    if (red ? tradeUpSchema.gold_collection_for(input.defIndex, input.paintKit).empty()
                            : !tradeUpSchema.has_outcome(input.defIndex, input.paintKit, rarity + 1)) {
                        ++skippedNoOutcome;
                        continue;
                    }
                    if (!includeKept && tradeup_worth_keeping(item, input)) {
                        ++skippedKept;
                        continue;
                    }
                    const long long cents = tradeup_input_cents(item);
                    if (maxCents > 0) {
                        if (cents <= 0) {
                            ++skippedUnpriced;
                            continue;
                        }
                        if (cents > maxCents) {
                            ++skippedOverLimit;
                            continue;
                        }
                    }
                    pool.push_back({ input, cents, collection, order++ });
                }
            });

            // Grouping. StatTrak and non-StatTrak never share a contract, so
            // "both" is two pools sorted separately and chunked separately.
            const auto sort_pool = [&grouping](std::vector<Pick>& picks) {
                std::stable_sort(picks.begin(), picks.end(), [&grouping](const Pick& a, const Pick& b) {
                    if (grouping == "price") {
                        // Unpriced last: an item nobody can value is the one
                        // to keep, not the one to feed in first.
                        const long long pa = a.cents > 0 ? a.cents : std::numeric_limits<long long>::max();
                        const long long pb = b.cents > 0 ? b.cents : std::numeric_limits<long long>::max();
                        return pa != pb ? pa < pb : a.order < b.order;
                    }
                    if (grouping == "collection") {
                        return a.collection != b.collection ? a.collection < b.collection : a.order < b.order;
                    }
                    if (grouping == "float") {
                        return a.input.wear != b.input.wear ? a.input.wear < b.input.wear : a.order < b.order;
                    }
                    return a.order < b.order;
                });
            };
            const std::size_t perContract = red ? kRedTradeUpInputs : kTradeUpInputs;
            std::vector<std::vector<Pick>> contracts;
            std::vector<Pick> leftover;
            for (const bool statTrak : { false, true }) {
                std::vector<Pick> picks;
                for (const Pick& pick : pool) {
                    if (pick.input.statTrak == statTrak) {
                        picks.push_back(pick);
                    }
                }
                sort_pool(picks);
                std::size_t i = 0;
                for (; i + perContract <= picks.size(); i += perContract) {
                    contracts.emplace_back(picks.begin() + static_cast<std::ptrdiff_t>(i),
                                           picks.begin() + static_cast<std::ptrdiff_t>(i + perContract));
                }
                leftover.insert(leftover.end(), picks.begin() + static_cast<std::ptrdiff_t>(i), picks.end());
            }

            const CurrencyDefinition& currency = display_currency();
            long long inputsCents = 0;
            bool inputsPriced = true;
            std::map<std::string, int> collectionCounts;
            for (const auto& contract : contracts) {
                for (const Pick& pick : contract) {
                    if (pick.cents > 0) inputsCents += pick.cents; else inputsPriced = false;
                    ++collectionCounts[pick.collection];
                }
            }
            json::Value plan = json::Value::object();
            plan.set("mode", std::string(red ? "red" : "standard"));
            plan.set("rarity", std::string(tradeup_rarity_name(rarity)));
            plan.set("contracts", static_cast<long long>(contracts.size()));
            plan.set("items", static_cast<long long>(contracts.size() * perContract));
            plan.set("leftover", static_cast<long long>(leftover.size()));
            plan.set("skippedNoOutcome", static_cast<long long>(skippedNoOutcome));
            plan.set("skippedUnpriced", static_cast<long long>(skippedUnpriced));
            plan.set("skippedOverLimit", static_cast<long long>(skippedOverLimit));
            plan.set("skippedKept", static_cast<long long>(skippedKept));
            plan.set("inputsCents", inputsPriced && !contracts.empty() ? json::Value(inputsCents) : json::Value());
            plan.set("inputs", inputsPriced && !contracts.empty()
                                   ? json::Value(format_currency_value(inputsCents, currency))
                                   : json::Value());
            {
                json::Value list = json::Value::array();
                for (const auto& [key, count] : collectionCounts) {
                    json::Value row = json::Value::object();
                    row.set("name", tradeup_collection_name(key));
                    row.set("count", static_cast<long long>(count));
                    list.push_back(std::move(row));
                }
                plan.set("collections", std::move(list));
            }
            {
                std::lock_guard<std::mutex> lock(tradeUpAuto->mutex);
                plan.set("running", tradeUpAuto->running);
            }
            const auto plural = [](long long n, const char* one, const char* many) {
                return std::to_string(n) + " " + (n == 1 ? one : many);
            };
            if (dryRun) {
                plan.set("message", contracts.empty()
                    ? "Not enough items for a contract."
                    : plural(static_cast<long long>(contracts.size()), "contract", "contracts") + " from " +
                          std::to_string(contracts.size() * perContract) + " items" +
                          (leftover.empty() ? "." : ", " + std::to_string(leftover.size()) + " left over."));
                responder.ok(std::move(plan));
                return;
            }
            if (contracts.empty()) {
                responder.fail("Not enough items for a contract.");
                return;
            }
            {
                std::lock_guard<std::mutex> lock(tradeUpAuto->mutex);
                if (tradeUpAuto->running) {
                    responder.fail("An auto trade-up is already running - wait for it to finish.");
                    return;
                }
                tradeUpAuto->running = true;
            }
            plan.set("started", true);
            plan.set("message", "Running " + plural(static_cast<long long>(contracts.size()), "contract", "contracts") +
                                    "\xE2\x80\xA6");
            responder.ok(plan);

            // The run, by value. Up to kMaxMintBatchContracts contracts per
            // host request and transaction (18 Oct 2026; one at a time on a
            // host without mint_tradeup_batch); three refusals in a row stop a
            // one-at-a-time run (a host that went away, not three unlucky
            // contracts); the grid fills in as each batch lands.
            std::thread([&host, &dispatcher, contract_input_lines, contract_row, tradeUpAuto, contracts, plan, currency,
                         plural]() {
                // 18 Oct 2026: no backend saves while this runs (see
                // InventoryManager::BulkMintRun); one goes out at the end.
                const InventoryManager::BulkMintRun hold(host.inventory());

                json::Value opened = json::Value::array();
                json::Value failures = json::Value::array();
                long long done = 0;
                long long failed = 0;
                long long totalCents = 0;
                long long unpriced = 0;
                int consecutiveFailures = 0;
                std::string stopReason;
                constexpr int kStopAfterConsecutiveFailures = 3;
                constexpr std::size_t kAdoptBatch = 10;  // one-at-a-time mode only

                // Per contract, fixed for the run: its inputs, its preview (the
                // results card's "from" line, and the legality check before
                // anything is sent) and its idempotency key -- a batch asked
                // again, or retried one contract at a time, replays.
                std::vector<std::vector<TradeUpInput>> inputsOf(contracts.size());
                std::vector<TradeUpPreview> previewOf(contracts.size());
                std::vector<std::string> uids(contracts.size());
                for (std::size_t i = 0; i < contracts.size(); ++i) {
                    for (const Pick& pick : contracts[i]) {
                        inputsOf[i].push_back(pick.input);
                    }
                    previewOf[i] = preview_tradeup(tradeUpSchema, inputsOf[i]);
                    uids[i] = generate_client_uid();
                }

                // Adopted in batches, one persist each, and inventory.changed at
                // most every 1.5 s -- each one makes the page re-read the
                // inventory, float ranks, missions and the team.
                std::vector<InventoryItem> mintedBatch;
                std::vector<long long> consumedBatch;
                auto lastChanged = std::chrono::steady_clock::now() - std::chrono::seconds(10);
                bool changedPending = false;
                const auto adopt_batch = [&](bool finalBatch) {
                    if (!mintedBatch.empty() || !consumedBatch.empty()) {
                        host.run_on_state_thread([&]() {
                            host.state().remove_host_consumed(consumedBatch);
                            if (!mintedBatch.empty()) {
                                host.state().adopt_host_minted_items(mintedBatch);
                            }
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
                const auto progress = [&](std::size_t index, const std::string& label) {
                    json::Value event = json::Value::object();
                    event.set("done", static_cast<long long>(index));
                    event.set("total", static_cast<long long>(contracts.size()));
                    event.set("opened", done);
                    event.set("name", label);
                    dispatcher.emit("tradeup.progress", std::move(event));
                };
                const auto refuse = [&](std::size_t i, const std::string& reason) {
                    ++failed;
                    json::Value failure = json::Value::object();
                    failure.set("name", "Contract " + std::to_string(i + 1));
                    failure.set("reason", reason.empty() ? std::string("refused") : reason);
                    failures.push_back(std::move(failure));
                };
                const auto consume_inputs = [&](std::size_t i) {
                    for (const TradeUpInput& input : inputsOf[i]) {
                        consumedBatch.push_back(input.dbItemId);
                    }
                };
                const auto take_output = [&](std::size_t i, const InventoryItem& output) {
                    ++done;
                    consume_inputs(i);
                    mintedBatch.push_back(output);
                    json::Value row = contract_row(output, inputsOf[i].size(), previewOf[i], currency);
                    if (row["priceCents"].is_number()) {
                        totalCents += row["priceCents"].as_integer(0);
                    } else {
                        ++unpriced;
                    }
                    opened.push_back(std::move(row));
                };

                // ---- one contract: an older host, or a batch whose contracts
                // need their own reasons. False when the run has to stop.
                const auto run_one = [&](std::size_t i) -> bool {
                    std::vector<std::string> lines;
                    std::string error;
                    const std::string body = "uid=" + uids[i] + "\n" + contract_input_lines(inputsOf[i]);
                    if (!host.inventory().mint_request("mint_tradeup", body, lines, error)) {
                        refuse(i, error.empty() ? std::string("the host refused the contract") : error);
                        if (++consecutiveFailures >= kStopAfterConsecutiveFailures) {
                            stopReason = "Stopped after " + std::to_string(consecutiveFailures) +
                                         " refusals in a row (" + error + ").";
                            return false;
                        }
                        return true;
                    }
                    consecutiveFailures = 0;
                    for (const std::string& line : lines) {
                        InventoryItem item;
                        if (line.rfind("ITEM\t", 0) == 0 && InventoryManager::parse_service_item_line(line, item)) {
                            take_output(i, item);
                            return true;
                        }
                    }
                    refuse(i, "the host ran the contract but returned no item");
                    consume_inputs(i);
                    return true;
                };

                // ---- the run: batches of up to kMaxMintBatchContracts -------
                bool batchSupported = true;
                std::size_t next = 0;
                while (next < contracts.size() && stopReason.empty()) {
                    progress(next, "Contract " + std::to_string(next + 1));

                    if (!batchSupported) {
                        if (previewOf[next].valid) {
                            if (!run_one(next)) {
                                break;
                            }
                        } else {
                            refuse(next, previewOf[next].problem);
                        }
                        ++next;
                        if (mintedBatch.size() >= kAdoptBatch) {
                            adopt_batch(false);
                        }
                        continue;
                    }

                    const std::size_t chunkStart = next;
                    std::vector<std::size_t> chunk;
                    std::vector<std::size_t> invalidHere;
                    while (next < contracts.size() && chunk.size() < InventoryManager::kMaxMintBatchContracts) {
                        if (previewOf[next].valid) {
                            chunk.push_back(next);
                        } else {
                            invalidHere.push_back(next);
                        }
                        ++next;
                    }
                    if (chunk.empty()) {
                        for (std::size_t i : invalidHere) {
                            refuse(i, previewOf[i].problem);
                        }
                        continue;
                    }

                    std::string body;
                    for (std::size_t i : chunk) {
                        body += "contract=" + uids[i] + "\n" + contract_input_lines(inputsOf[i]);
                    }
                    std::vector<std::string> lines;
                    std::string error;
                    bool answered = host.inventory().mint_request("mint_tradeup_batch", body, lines, error);
                    if (!answered && error.find("Unknown action") != std::string::npos) {
                        log_info("tradeup", "the host has no batched trade-up yet; running one at a time");
                        batchSupported = false;
                        next = chunkStart;  // this chunk again, singly (its invalid ones are refused there)
                        continue;
                    }
                    for (std::size_t i : invalidHere) {
                        refuse(i, previewOf[i].problem);
                    }
                    if (!answered) {
                        log_warn("tradeup", "a batch of " + std::to_string(chunk.size()) +
                                                " contracts was not answered (" + error + "); asking again");
                        lines.clear();
                        error.clear();
                        answered = host.inventory().mint_request("mint_tradeup_batch", body, lines, error);
                    }
                    if (!answered) {
                        log_warn("tradeup", "batch refused (" + error + "); running those one at a time");
                        for (std::size_t i : chunk) {
                            if (!run_one(i)) {
                                break;
                            }
                        }
                        adopt_batch(false);
                        continue;
                    }
                    consecutiveFailures = 0;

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
                    for (std::size_t i : chunk) {
                        const auto unit = units.find(uids[i]);
                        if (unit == units.end()) {
                            refuse(i, "the host did not answer for this contract");
                            continue;
                        }
                        if (!unit->second.first) {
                            refuse(i, unit->second.second);
                            continue;
                        }
                        const auto item = mintedByUid.find(uids[i]);
                        if (item == mintedByUid.end()) {
                            refuse(i, "the host ran the contract but returned no item");
                            consume_inputs(i);
                            continue;
                        }
                        take_output(i, item->second);
                    }
                    adopt_batch(false);
                }
                adopt_batch(true);
                progress(contracts.size(), std::string());

                std::string message = plural(done, "contract run.", "contracts run.");
                if (failed > 0) {
                    message += " " + plural(failed, "was refused.", "were refused.");
                }
                if (!stopReason.empty()) {
                    message += " " + stopReason;
                }
                json::Value result = plan;
                result.set("opened", done);
                result.set("failed", failed);
                result.set("stopped", !stopReason.empty());
                const bool fullyPriced = done > 0 && unpriced == 0;
                result.set("totalCents", fullyPriced ? json::Value(totalCents) : json::Value());
                result.set("total", fullyPriced ? json::Value(format_currency_value(totalCents, currency)) : json::Value());
                result.set("results", std::move(opened));
                result.set("failures", std::move(failures));
                result.set("message", message);
                result.set("finishedAt", static_cast<long long>(std::time(nullptr)));
                result.set("started", false);
                result.set("running", false);
                {
                    std::lock_guard<std::mutex> lock(tradeUpAuto->mutex);
                    tradeUpAuto->last = result;
                    tradeUpAuto->running = false;
                }
                dispatcher.emit("tradeup.finished", std::move(result));
            }).detach();
        });
}

}  // namespace bridge
}  // namespace cs
