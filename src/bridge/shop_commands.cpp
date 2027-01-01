// ---------------------------------------------------------------------------
// The shop: "shop/...", and the season rewards table a player reads.
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "shop_rows.hpp"
#include "discord_link_calls.hpp"

namespace cs {
namespace bridge {

namespace {

/**
 * The most units one purchase may buy.
 *
 * A hundred is not a database limit or a protocol limit; it is the point past
 * which a single confirm click stops being a decision a person made. Every unit
 * is a real item row with its own rolled float and seed, built here and shipped
 * to the backend in one message, so the cost is linear and visible -- but the
 * reason for the number is the wallet, not the bytes.
 */
//
// 11 Nov 2026 (the owner's call): a thousand for everybody, the same as the
// admin shelf, so players can buy 100 / 250 / 500 / 1,000 cases in one go. The
// confirm box still shows the total and what is left, and still caps the
// number at what the wallet can cover. The host takes 1,000 units in one
// request (kMaxMintPurchaseUnits) for any account.
constexpr long long kMaxBulkPurchase = 1000;

// The admin shelf's own ceiling (18 Oct 2026, the owner's call): admins stock
// up in bulk, and 100 a click meant ten clicks for a thousand cases. Sent in
// chunks of purchase_units_per_request() (below): one request on a current
// host, sixteen of 64 (~1.5 s) on an older one -- inside the page's 15 s limit.
constexpr long long kMaxAdminBulkPurchase = 1000;

// 18 Oct 2026: units per `mint_purchase` request. A current host takes up to
// kMaxMintPurchaseUnits in one request (and writes them in a handful of
// statements), so a 1,000-case order is one round trip instead of sixteen.
// An older host refuses more than kMaxMintUnits before touching anything
// ("between 1 and 64 idempotency keys"); the first such refusal drops this to
// kMaxMintUnits for the rest of the launcher's run, and the order carries on
// in chunks. The unit keys depend on the unit's index in the order, not on
// the chunking, so re-chunking can never buy a unit twice.
std::atomic<long long> g_purchaseUnitsPerRequest{
    static_cast<long long>(InventoryManager::kMaxMintPurchaseUnits)};

long long purchase_units_per_request()
{
    return g_purchaseUnitsPerRequest.load();
}

// True when `error` is an older host refusing a request of `chunk` units for
// its size alone -- in which case the caller re-sends in smaller chunks.
bool host_refused_purchase_size(const std::string& error, long long chunk)
{
    if (chunk <= static_cast<long long>(InventoryManager::kMaxMintUnits) ||
        error.find("idempotency keys") == std::string::npos) {
        return false;
    }
    g_purchaseUnitsPerRequest.store(static_cast<long long>(InventoryManager::kMaxMintUnits));
    log_info("shop", "the host takes at most " + std::to_string(InventoryManager::kMaxMintUnits) +
                         " units per purchase request; sending smaller chunks");
    return true;
}

}  // namespace

// Registers the commands for the shop.
void register_shop_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;
    GameProcess& game = context.game;
    InventoryPricing& pricing = context.pricing;
    InventoryPriceCache& prices = context.prices;
    ItemImageResolver& images = context.images;
    const auto friendsCache = context.friendsCache;
    const auto shopCache = context.shopCache;
    const auto profileCache = context.profileCache;
    const auto seasonRewardsCache = context.seasonRewardsCache;
    const auto flash_price_of_round = make_flash_price_of_round(pricing, host);
    const auto build_shop_row = make_build_shop_row(host, images);
    const auto season_json = make_season_json();
    const auto notify_discord_name = make_notify_discord_name(host);

    // -- shop -----------------------------------------------------------------
    //
    // 6 Nov 2026: THE SHOP SELLS EVERYTHING. shop/catalog below lists every
    // container the price sheet can value, at the sheet, to every player. The
    // curated season shelf (four cases, four capsules, an admin's offsets),
    // the per-player shelf rerolled with refresh tokens, the weekly unlock and
    // the key surcharge are all gone. The table and the four helpers that
    // follow (kShopCatalog, default_rotation, row_price_cents, the slot
    // counts) survive ONLY because the admin panel's season-rotation
    // commands (admin/shop-state, admin/shop-rotation, admin/shop-randomize)
    // still read them; the shop itself does not. Those commands have had no
    // page since 22 Oct 2026 and can go in a later cleanup.

    /**
     * The shop (6 Nov 2026: the whole catalog).
     *
     * EVERY container the price sheet can value -- weapon cases, sticker and
     * autograph capsules, souvenir packages -- at the sheet's own figure, for
     * every player. This is the admin shelf of 6 Oct 2026 made the shop
     * itself: the curated four-and-four season shelf, the per-player shelf
     * rerolled with refresh tokens (22 Oct), the weekly unlock (24 Sep) and
     * the key surcharge (12 Sep) are all gone, ahead of the CS2-skin and
     * battle-pass work. What is left is simple to state: if the sheet prices
     * it and the grant path can create it, it is on the shelf at that price.
     *
     * Three sections in one call -- the catalog, the live flash rounds, the
     * tools -- plus the season window and the Name Change, because they are
     * one moment: a page that fetched them separately could draw a season's
     * last second next to the next season's flash round.
     *
     * The page does the searching, filtering, sorting and paging; this sends
     * the rows once (per account, cached ten seconds) and the counts per kind
     * so the filter can say "Weapon cases (39)" without a second pass.
     *
     * Thread::Background: resolving each name walks the item catalog, and the
     * flash rounds are a backend read.
     */
    dispatcher.register_command("shop/catalog", Thread::Background,
        [&host, &pricing, build_shop_row, flash_price_of_round, season_json, shopCache](
            const json::Value&, Responder responder) {
            // Keyed by account: the reply carries the signed-in wallet. The
            // season countdown inside a cached reply ages by at most the TTL,
            // which is noise against a window measured in days.
            const std::string cacheKey =
                std::to_string(host.inventory().status().steamId64);
            if (shopCache->serve(responder, cacheKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(shopCache->fetch_mutex());
            if (shopCache->serve(responder, cacheKey)) {
                return;
            }

            const std::time_t now = std::time(nullptr);
            const CurrencyDefinition& currency = display_currency();
            json::Value result = json::Value::object();

            // 7 Oct 2026: read on the thread that owns the player's record.
            // This command runs on a background thread, and reading the record
            // from here while the window thread changed it (a sign-out, a
            // wallet update) was a small chance of reading rubbish.
            bool signedIn = false;
            long long walletCents = 0;
            host.run_on_state_thread([&]() {
                if (const PlayerProfile* current = host.state().current_player()) {
                    signedIn = true;
                    walletCents = current->walletBalanceCents;
                }
            });
            result.set("signedIn", signedIn);
            set_money(result, "wallet", walletCents, currency);
            result.set("currency", currency.code);
            result.set("money", currency_json(currency));
            // The ceiling on one purchase, so the stepper cannot offer a
            // number the launcher would then quietly reduce: a thousand for
            // everybody since 11 Nov 2026 (was a hundred for a player).
            result.set("maxBulk", host.inventory().status().isAdmin ? kMaxAdminBulkPurchase
                                                                      : kMaxBulkPurchase);

            // The window is arithmetic and always available; the flash rounds
            // are a backend read and may not be. A shop that cannot reach the
            // backend still shows the right countdown and the whole shelf,
            // which is more use than an error page.
            SeasonRow season;
            std::vector<FlashRoundRow> flashRounds;
            std::string error;
            if (!host.inventory().shop_state(now, season, flashRounds, error)) {
                flashRounds.clear();
            }
            result.set("season", season_json(season, now));

            // The catalog. Three kinds and nothing else: no gift packages,
            // music kit boxes, pin capsules, graffiti boxes or patch packs.
            // Unpriced containers are left off -- the host would refuse them
            // as "not for sale here" anyway, and a shelf of unpriced holes
            // helps nobody -- and so is anything the grant path cannot
            // create (build_shop_row's own rule).
            json::Value items = json::Value::array();
            std::unordered_set<std::string> seen;
            long long cases = 0, capsules = 0, souvenirs = 0;
            for (const cs::ItemCatalogEntry& entry : all_catalog_entries()) {
                if (entry.collection != std::string_view("Cases")) {
                    continue;
                }
                const char* kind = nullptr;
                if (is_weapon_case(entry.name)) {
                    kind = "case";
                } else if (is_sticker_container(entry.name)) {
                    kind = "capsule";
                } else if (entry.name.find("Souvenir Package") != std::string_view::npos) {
                    kind = "souvenir";
                } else {
                    continue;
                }
                std::string name(entry.name);
                if (!seen.insert(name).second) {
                    continue;
                }
                // The sheet's own figure, which is exactly what the host
                // charges (inventory_manager: mint_purchase), so the card and
                // the receipt cannot disagree.
                // 20 Dec 2026: this week's shop price (host_shop_prices.hpp),
                // the sheet when the week has none -- what the host charges.
                const long long weekCents = host.inventory().shop_week_cents(name);
                const long long sheetCents = weekCents > 0 ? weekCents : pricing.sheet_cents_for_key(name);
                if (sheetCents <= 0) {
                    continue;
                }
                json::Value row;
                if (!build_shop_row(name, sheetCents, kind, currency, row)) {
                    continue;
                }
                items.push_back(std::move(row));
                if (kind == std::string_view("case")) ++cases;
                else if (kind == std::string_view("capsule")) ++capsules;
                else ++souvenirs;
            }
            {
                json::Value counts = json::Value::object();
                counts.set("cases", cases);
                counts.set("capsules", capsules);
                counts.set("souvenirs", souvenirs);
                result.set("counts", std::move(counts));
            }

            // Flash rounds. Only live ones reach here -- the backend filters by
            // window, cancellation and remaining stock -- so everything in this
            // array is something a player can actually buy right now.
            json::Value flash = json::Value::array();
            for (const FlashRoundRow& round : flashRounds) {
                const long long roundPrice = flash_price_of_round(round);
                if (roundPrice <= 0) {
                    // Neither the sheet nor the saved fallback can price it.
                    // Skipped for the same reason an unresolvable name is: the
                    // shop must never offer something it cannot quote.
                    continue;
                }
                json::Value item;
                if (!build_shop_row(round.itemName, roundPrice, "flash", currency, item)) {
                    continue;
                }
                json::Value row = json::Value::object();
                row.set("flashId", std::to_string(round.flashId));
                row.set("item", std::move(item));
                // Priced from the sheet HERE, not read from whatever figure the
                // row was saved with -- the same rule the shelf follows, so a
                // regenerated sheet moves a running round's price too.
                set_money(row, "price", roundPrice, currency);
                // The "was" figure: what the shelf charges for the same thing,
                // which is now simply the sheet. Zero when the sheet cannot
                // value it, and the page then draws no comparison.
                set_money(row, "shelfPrice", pricing.sheet_cents_for_key(round.itemName), currency);
                row.set("stockTotal", round.stockTotal);
                row.set("stockRemaining", round.stockTotal - round.stockSold);
                row.set("startsAt", static_cast<long long>(round.startsAt));
                row.set("endsAt", static_cast<long long>(round.endsAt));
                flash.push_back(std::move(row));
            }

            // The tools shelf: a name tag and a storage unit at the fixed
            // prices in shop_tools.hpp. Always stocked -- it is not on the
            // sheet and no admin curates it -- and priced from the same table
            // the host charges from, so the quote and the charge cannot come
            // apart. Drawn as the last row, under a flash round when one is
            // running.
            json::Value tools = json::Value::array();
            for (const cs::ShopToolRow& tool : cs::kShopTools) {
                json::Value item;
                if (!build_shop_row(tool.name, tool.priceCents, "tool", currency, item)) {
                    continue;
                }
                tools.push_back(std::move(item));
            }

            // The Name Change (27 Sep 2026). Not an item -- nothing goes into
            // the inventory -- so it is its own object beside the tools rather
            // than a row among them. A chosen name is locked, and this is the
            // one way to change it. The price is the host's setting (admins
            // change it on Items & Shop); `available` is false when the host
            // could not be asked or predates the feature, and the page then
            // draws no card rather than one it cannot sell.
            {
                json::Value nameChange = json::Value::object();
                long long nameCents = 0;
                std::string nameError;
                const bool priced = signedIn &&
                                    host.inventory().name_change_price(nameCents, nameError) &&
                                    nameCents > 0;
                nameChange.set("available", priced);
                set_money(nameChange, "price", priced ? nameCents : 0, currency);
                nameChange.set("currentName", host.inventory().status().personaName);
                nameChange.set("nameChosen", host.inventory().status().displayNameChosen);
                nameChange.set("minLength", static_cast<long long>(kDisplayNameMinLength));
                nameChange.set("maxLength", static_cast<long long>(kDisplayNameMaxLength));
                nameChange.set("allowedExtra", std::string(kDisplayNameAllowedExtra));
                result.set("nameChange", std::move(nameChange));
            }

            result.set("items", std::move(items));
            result.set("flashRounds", std::move(flash));
            result.set("tools", std::move(tools));
            shopCache->store(cacheKey, result);
            responder.ok(std::move(result));
        });

    /**
     * Buys one container -- off the shelf, or out of a flash round -- or a
     * tool.
     *
     * The order of operations is the whole of the correctness here:
     *
     *   1. Re-price from the SHEET (or the flash round's own row). The page
     *      sends a name and, for a flash round, an id -- never a price. A
     *      client that could name its own price would.
     *   2. For a flash round, CLAIM one unit of global stock. This is the
     *      contended resource and it goes first: the claim is a row lock on
     *      the host, so two players clicking the last unit produce one
     *      purchase and one refusal.
     *   3. The HOST mints and takes the money in one transaction (below).
     *   4. Adopt the host's answer.
     *   5. Release the claim if nothing was minted.
     *
     * 6 Nov 2026: a plain container is sent WITHOUT `shop=1`, so the host
     * prices it "at the price sheet's own valuation" -- the in-game store's
     * rule and the old admin shelf's. That is also what a host from before
     * this change does with it, so a new launcher buys correctly against the
     * VPS before the host there is redeployed. `shop=1` goes with the two
     * things the sheet cannot price: a flash round (`flash=<id>`) and a tool.
     */
    dispatcher.register_command("shop/purchase", Thread::Background,
        [&host, &dispatcher, &pricing, flash_price_of_round](
            const json::Value& params, Responder responder) {
            const std::string requested = trim_copy(params["name"].as_string());
            if (requested.empty()) {
                responder.fail("Nothing selected.");
                return;
            }
            const unsigned long long flashId =
                std::strtoull(trim_copy(params["flashId"].as_string()).c_str(), nullptr, 10);
            // 7 Oct 2026: the page's key for this press of Buy (see
            // purchase_unit_uid). Absent is allowed -- an older page -- and
            // buys the way it always did. Present but malformed is refused.
            const std::string requestKey = trim_copy(params["requestKey"].as_string());
            if (!requestKey.empty() && !valid_request_key(requestKey)) {
                responder.fail("The purchase request was not valid. Close the dialog and try again.");
                return;
            }

            // How many, in one go.
            //
            // CLAMPED, not validated-and-refused. The page holds its stepper to
            // the same bounds, so a value outside them did not come from the
            // stepper -- and the useful answer to "buy 0" or "buy 5000" is one
            // case and a hundred, not an error dialog. The ceiling exists
            // because one click should not be able to empty a wallet on a
            // mistyped digit, and because every unit is a row this process
            // builds, rolls a float for, and ships in a single message.
            // A thousand for everybody since 11 Nov 2026 (a player's was a
            // hundred), which the host takes in one request. The page's
            // stepper reads the same ceiling off
            // shop/catalog (`maxBulk`).
            const bool adminBuyer = host.inventory().status().isAdmin;
            const long long maxBulk = adminBuyer ? kMaxAdminBulkPurchase : kMaxBulkPurchase;
            long long quantity = params["quantity"].as_integer(1);
            if (quantity < 1) {
                quantity = 1;
            }
            if (quantity > maxBulk) {
                quantity = maxBulk;
            }
            // A FLASH ROUND IS ONE PER PURCHASE, and clamping rather than
            // refusing is deliberate -- the page hides its stepper for a round
            // and cannot ask for more, so a bigger number did not come from a
            // player and does not deserve an error dialog.
            //
            // The stock is global and deliberately small: the whole shape of a
            // flash round is a handful of units and a queue of people wanting
            // them. Letting one click take ten of twelve turns scarcity into a
            // race won by whoever types fastest, which is not the same game.
            if (flashId != 0) {
                quantity = 1;
            }

            const cs::ItemCatalogEntry* resolved = host.state().find_catalog_entry_by_name(
                requested, ClientState::CatalogFilter::ContainersOnly);
            if (resolved == nullptr) {
                responder.fail("That item is not for sale.");
                return;
            }
            const std::string catalogName(resolved->name);

            const unsigned long long steamId = host.inventory().status().steamId64;
            if (steamId == 0) {
                responder.fail("You are not signed in.");
                return;
            }

            // The tools shelf and the flash rounds go to the host as the
            // shop (`shop=1`); a plain container goes as a sheet-priced mint,
            // the way the in-game store buys.
            const long long toolCents = cs::shop_tool_price_cents(catalogName);
            const bool shopMode = toolCents > 0 || flashId != 0;

            // 1. The price. The flash round's own row, the tool's fixed
            //    figure, or the sheet.
            long long price = 0;  // US cents
            bool claimed = false;
            int remaining = 0;

            if (flashId != 0) {
                // The live rounds are the only thing read before a flash
                // purchase; a plain container needs no round trip at all.
                const std::time_t now = std::time(nullptr);
                SeasonRow season;
                std::vector<FlashRoundRow> flashRounds;
                std::string error;
                if (!host.inventory().shop_state(now, season, flashRounds, error)) {
                    responder.fail(error.empty() ? "The shop is not reachable right now." : error);
                    return;
                }
                const FlashRoundRow* round = nullptr;
                for (const FlashRoundRow& candidate : flashRounds) {
                    if (candidate.flashId == flashId) {
                        round = &candidate;
                        break;
                    }
                }
                // Not "sold out": a flash round the backend no longer lists as
                // live may have ended, been pulled or sold out, and the claim
                // below is what says which. This only catches an id the page
                // invented.
                if (round == nullptr || round->itemName != catalogName) {
                    responder.fail("That flash round is no longer running.");
                    return;
                }
                price = flash_price_of_round(*round);  // US cents

                // 2. Claim the units BEFORE taking any money. The refusal here
                //    is the sold-out message, and it is the host's word.
                FlashRoundRow claimedRound;
                if (!host.inventory().shop_claim_flash_stock(flashId, claimedRound, remaining,
                                                             error)) {
                    responder.fail(error.empty() ? "That flash round is sold out." : error);
                    return;
                }
                claimed = true;
                // The host's ROW, repriced from the sheet here -- not the
                // figure the page was drawn with, and not a number the page
                // could have sent. Same computation the card showed a moment
                // ago, so the quote and the charge cannot come apart.
                price = flash_price_of_round(claimedRound);
            } else if (toolCents > 0) {
                // The tools shelf. A pre-check: the host prices again from
                // the same table and its answer is what the receipt quotes.
                price = toolCents;
            } else {
                // The sheet's own figure -- the same computation the page saw
                // a moment ago and the one the host repeats, so the quote and
                // the charge cannot come apart. 0 is "the sheet cannot value
                // it", which is "not for sale" and is refused below without
                // a round trip.
                // 20 Dec 2026: this week's shop price, the sheet when none --
                // the same figure the card shows (shop/catalog).
                const long long weekCents = host.inventory().shop_week_cents(catalogName);
                price = weekCents > 0 ? weekCents : pricing.sheet_cents_for_key(catalogName);
            }
            // 20 Dec 2026 (review): the unit price the player was shown, sent
            // to the host, which refuses the buy if its price is higher. The
            // screen's figure when it sends one, else this launcher's own.
            const long long shownCents = params["expectedCents"].as_integer(0);
            const long long expectCents = shownCents > 0 ? shownCents : price;

            // Everything from here on is the TOTAL. `price` stays the unit
            // price because that is what the receipt quotes and what the shelf
            // showed; `total` is what actually leaves the wallet. Keeping the
            // two named apart is what stops a bulk purchase quoting a figure
            // ten times smaller than it charged.
            const auto releaseClaim = [&host, flashId, &claimed]() {
                if (claimed) {
                    host.inventory().shop_release_flash_claim(flashId);
                }
            };

            if (price <= 0) {
                releaseClaim();
                responder.fail("That item is not for sale.");
                return;
            }
            // quantity is 1 for a flash round, so this is the shelf's total or
            // the round's single unit -- never a multiple of a claimed one.
            //
            // NOT const any more: this is the PRE-CHECK's figure, and step 5
            // replaces it with what the host actually charged. It is still
            // computed, because a price of 0 here means the item is not on this
            // shelf at all and that is worth refusing without a round trip.
            long long total = price * quantity;

            // 3. THE HOST MINTS IT AND THE HOST TAKES THE MONEY.
            //
            //    This used to be four local steps: build the items here with
            //    build_grant_items, debit ClientState's wallet, hand them to
            //    ClientState::add_acquired_items, and let the next push carry
            //    them to the database. Every one of those was a hole, and they
            //    were the LAST client-authoritative creation path left after
            //    the mint work:
            //
            //      * the items were created by this process, so the hardened
            //        save_inventory refused them on the push -- a purchased
            //        case arrived with dbItemId 0, could never obtain a row,
            //        was refused by every mint request that named it, and
            //        filed a refused_new_item integrity event on every push.
            //        A player could buy a case and never open it.
            //      * the wallet was the LOCAL number. `save` ignores
            //        balanceCents (D4), so the debit never reached the host:
            //        the purchase was free server-side and the balance came
            //        back at the next sync.
            //      * the price was computed on this side. It was computed
            //        honestly -- from the host's rotation and the host's sheet
            //        -- but a patched launcher is not obliged to be honest,
            //        and "the client tells the host what to charge" is the
            //        same defect as "the client tells the host its balance".
            //
            //    One request replaces all four. `mint_purchase` mints from the
            //    def index, prices from the host's own sheet (or, with
            //    `shop=1`, the tools table or the `flash=` round), debits the
            //    host wallet and inserts the rows in ONE transaction -- so
            //    there is no window where money has moved and items have not,
            //    and the compensation dance below step 5 used to do is gone
            //    with the window it covered. The uids are the idempotency
            //    keys: a retried request returns the same rows and charges
            //    nothing.
            //
            //    The local pricing above is kept, and is now only a PRE-CHECK
            //    -- it gives "that flash round is no longer running" without a
            //    round trip. The host decides again, and its answer is what
            //    the receipt quotes.
            //    IN CHUNKS. The host caps one mint request at
            //    InventoryManager::kMaxMintUnits keys (64) and refuses a
            //    bigger one outright -- a 100-case buy used to fail with
            //    "needs between 1 and 64 idempotency keys" and mint nothing.
            //    So the buy is sent as several requests of at most that many
            //    units. Each chunk is its own host transaction: a chunk that
            //    fails after an earlier one succeeded leaves the earlier
            //    units bought and paid for, which is reported as such below
            //    rather than pretended away -- the player has those cases.
            std::vector<InventoryItem> minted;
            long long walletAfter = -1;
            long long chargedTotal = 0;
            std::string mintError;
            long long unitsSent = 0;
            while (unitsSent < quantity) {
                const long long chunk = std::min<long long>(quantity - unitsSent, purchase_units_per_request());
                std::ostringstream mintBody;
                for (long long unit = 0; unit < chunk; ++unit) {
                    mintBody << "uid="
                             << purchase_unit_uid(requestKey, steamId, resolved->defIndex, flashId,
                                                  quantity, unitsSent + unit)
                             << '\n'
                             << "def=" << resolved->defIndex << '\n';
                }
                if (shopMode) {
                    mintBody << "shop=1\n";
                }
                if (flashId != 0) {
                    mintBody << "flash=" << flashId << '\n';
                }
                mintBody << "expect=" << expectCents << '\n';

                std::vector<std::string> mintLines;
                if (!host.inventory().mint_request("mint_purchase", mintBody.str(), mintLines,
                                                   mintError)) {
                    if (host_refused_purchase_size(mintError, chunk)) {
                        mintError.clear();
                        continue;  // the same units again, in smaller chunks
                    }
                    // This chunk minted nothing and charged nothing -- the
                    // host's transaction either committed or did not.
                    break;
                }
                unitsSent += chunk;

                for (const std::string& line : mintLines) {
                    InventoryItem item;
                    if (line.rfind("ITEM\t", 0) == 0 &&
                        InventoryManager::parse_service_item_line(line, item)) {
                        minted.push_back(std::move(item));
                    } else if (line.rfind("balanceCents=", 0) == 0) {
                        walletAfter = std::strtoll(line.c_str() + 13, nullptr, 10);
                    } else if (line.rfind("priceCents=", 0) == 0) {
                        chargedTotal += std::strtoll(line.c_str() + 11, nullptr, 10);
                    }
                }
            }

            if (minted.empty()) {
                // Nothing at all went through. The claimed unit goes back on
                // the shelf and that is the whole of the undo.
                releaseClaim();
                if (!mintError.empty()) {
                    responder.fail(mintError);
                } else if (unitsSent > 0) {
                    responder.fail("The host accepted the purchase but returned no items.");
                } else {
                    responder.fail("The purchase was refused.");
                }
                return;
            }
            const long long unitsBought = static_cast<long long>(minted.size());

            // 4. Adopt the host's answer -- the same path a minted unbox takes
            //    (web_view_host's bridge forwarder): the launcher learns about
            //    the item from the party that asked for it, BEFORE the game or
            //    the sync poll sees it, so the import binds the game's later
            //    file entry to this row instead of calling it a new local item.
            host.run_on_state_thread([&]() {
                // The wallet first: it is the authoritative balance the host
                // charged against, and the receipt below reads it back.
                if (walletAfter >= 0) {
                    host.state().adopt_wallet_balance(walletAfter);
                }
                host.state().adopt_host_minted_items(minted);
            });

            // 5. The receipt quotes what the HOST charged.
            if (chargedTotal > 0) {
                total = chargedTotal;
                price = unitsBought > 0 ? chargedTotal / unitsBought : chargedTotal;
            }

            // 7 Oct 2026: the balance the host just reported, read on the right
            // thread when the host did not send one.
            long long walletShown = walletAfter;
            if (walletShown < 0) {
                host.run_on_state_thread([&]() {
                    const PlayerProfile* current = host.state().current_player();
                    walletShown = current ? current->walletBalanceCents : 0;
                });
            }
            const CurrencyDefinition& currency = display_currency();
            const std::string countLabel =
                unitsBought > 1 ? (std::to_string(unitsBought) + "x " + catalogName) : catalogName;
            // A later chunk refused after an earlier one landed: say so, with
            // the host's reason, instead of a receipt that reads as complete.
            const std::string shortfall = unitsBought < quantity
                ? " Only " + std::to_string(unitsBought) + " of " + std::to_string(quantity) +
                      " went through" + (mintError.empty() ? std::string(".") : ": " + mintError)
                : std::string();
            json::Value result = json::Value::object();
            result.set("name", catalogName);
            result.set("quantity", unitsBought);
            result.set("requested", quantity);
            // Both figures, because they answer different questions: `price` is
            // what one costs, `total` is what this purchase cost. A page that
            // had only the unit price would have to multiply -- and doing money
            // arithmetic on the page is the thing this bridge does not do.
            set_money(result, "price", price, currency);
            set_money(result, "total", total, currency);
            set_money(result, "wallet", walletShown, currency);
            result.set("currency", currency.code);
            result.set("flashId", claimed ? std::to_string(flashId) : std::string());
            result.set("stockRemaining", claimed ? remaining : 0);
            result.set("message",
                       claimed ? countLabel + " secured — " + std::to_string(remaining) +
                                     " left in the flash round."
                               : countLabel + " added to your inventory." + shortfall);
            responder.ok(std::move(result));

            dispatcher.emit("inventory.changed");
        });

    // -- season rewards, as a player reads them --------------------------------

    /**
     * What each rank tier is paid when the season ends.
     *
     * THE SAME TABLE THE ADMIN EDITS, read through the same repository, so the
     * page a player is looking at can never disagree with what they are
     * actually paid. That is the entire reason this is a command rather than a
     * copy of the numbers in TypeScript.
     *
     * NOT ADMIN-GATED, and not in the admin build's optional set: every player
     * has to be able to see what a season is worth. What it deliberately does
     * NOT carry is the pool and the run history -- the pool is the shape of
     * what has not been granted yet, and the runs are somebody else's
     * business.
     *
     * Money goes through set_money like every other money field on this
     * bridge. The page draws the string and never formats one.
     *
     * Thread::Background: it is a backend read.
     */
    dispatcher.register_command("season-rewards/table", Thread::Background,
        [&host, season_json, seasonRewardsCache](const json::Value&, Responder responder) {
            // 7 Oct 2026: kept per account. The answer carries this player's
            // own games played this season, and it used to be kept under one
            // name for everybody, so signing in as someone else showed the
            // last player's count for up to a minute.
            const std::string rewardsKey = std::to_string(host.inventory().status().steamId64);
            if (seasonRewardsCache->serve(responder, rewardsKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(seasonRewardsCache->fetch_mutex());
            if (seasonRewardsCache->serve(responder, rewardsKey)) {
                return;
            }

            const std::time_t now = std::time(nullptr);
            const CurrencyDefinition& currency = display_currency();

            std::vector<SeasonRewardTier> tiers;
            std::vector<SeasonRewardBand> bands;
            int seasonGames = -1;
            std::string error;
            if (!host.inventory().season_rewards_table(tiers, bands, seasonGames, error)) {
                responder.fail(error.empty() ? "Season rewards are unavailable right now." : error);
                return;
            }

            json::Value result = json::Value::object();
            json::Value tierRows = json::Value::array();
            for (const SeasonRewardTier& tier : tiers) {
                json::Value row = json::Value::object();
                row.set("tier", tier.tier);
                row.set("expensive", tier.expensive);
                row.set("medium", tier.medium);
                row.set("cheap", tier.cheap);
                set_money(row, "money", tier.moneyCents, currency);
                tierRows.push_back(std::move(row));
            }
            json::Value bandRows = json::Value::array();
            for (const SeasonRewardBand& band : bands) {
                json::Value row = json::Value::object();
                row.set("band", band.band);
                row.set("sortOrder", band.sortOrder);
                // Both edges as money, because the tab draws "up to $5.00" in
                // its column header and the launcher owns that string.
                set_money(row, "min", band.minCents, currency);
                set_money(row, "max", band.maxCents, currency);
                bandRows.push_back(std::move(row));
            }

            // The season window, in the same shape the shop sends it, so the
            // Rewards tab counts down with exactly the code the shop does.
            // `now` travels with it for the same reason: the countdown is
            // drawn against the LAUNCHER's clock.
            //
            // current_season, NOT season_for. This read the raw calendar, so
            // an admin who moved a boundary moved the Shop tab's countdown and
            // not this one -- two clocks on two tabs of one launcher
            // disagreeing about when the season ends. current_season resolves
            // the stored window first and falls back to the same arithmetic
            // this used to do, so an unedited season is unchanged.
            SeasonRow season;
            std::string seasonError;
            host.inventory().current_season(now, season, seasonError);
            json::Value seasonValue = season_json(season, now);
            // `name` is the full thing a header draws and follows a rename;
            // `label` stays the bare derived token ("Beta", "4") because it is
            // what season-scoped lists key and sort on, and a renamed season
            // must still sort where its number puts it.
            seasonValue.set("name", season.displayName.empty()
                                        ? season_name(season.seasonNumber)
                                        : season.displayName);
            seasonValue.set("label", season_label(season.seasonNumber));

            result.set("tiers", std::move(tierRows));
            result.set("bands", std::move(bandRows));
            result.set("season", std::move(seasonValue));
            result.set("currency", currency.code);
            // The 25-game rule: how many matches this player has played this
            // season and how many the payout needs. -1 = the host did not say.
            result.set("seasonGames", seasonGames);
            result.set("seasonGamesNeeded", kSeasonRewardMinGames);
            seasonRewardsCache->store(rewardsKey, result);
            responder.ok(std::move(result));
        });

    /**
     * A PAID name change -- the Shop's Name Change (27 Sep 2026).
     *
     * Once a player has chosen a name it is locked; profile/name-set is only
     * for the first, free choice, and the host refuses it afterwards. This is
     * the way to change it: the page sends the new name and a request key,
     * never a price. The host checks the name, prices it from its own setting,
     * debits the wallet and writes the name in one transaction, so there is no
     * moment where the money has gone and the name has not changed. The key
     * makes a retried click charge nothing.
     *
     * Thread::Caller for the same reason as profile/name-set: the local
     * profile lives on that thread.
     */
    // 7 Oct 2026: on a background thread, for the same reason as
    // "profile/name-set" above.
    dispatcher.register_command("shop/name-change", Thread::Background,
        [&host, &dispatcher, profileCache, friendsCache, shopCache, notify_discord_name](
            const json::Value& params, Responder responder) {
            const std::string requested = trim_copy(params["name"].as_string());
            if (requested.empty()) {
                responder.fail("Enter the new name you want.");
                return;
            }
            std::string requestKey = trim_copy(params["requestKey"].as_string());
            if (requestKey.empty()) {
                requestKey = generate_client_uid();
            }
            long long charged = 0;
            long long balance = -1;
            std::string error;
            if (!host.inventory().buy_own_name_change(requested, requestKey, charged, balance, error)) {
                responder.fail(error.empty() ? "That name change could not be made." : error);
                return;
            }
            // The wallet the host charged against, then the name it stored.
            if (balance >= 0) {
                host.run_on_state_thread([&]() { host.state().adopt_wallet_balance(balance); });
            }
            const std::string shown = host.inventory().status().personaName;
            host.run_on_state_thread([&]() { host.state().set_current_username(shown); });
            profileCache->invalidate();
            friendsCache->invalidate();
            shopCache->invalidate();
            dispatcher.emit("social.changed");
            dispatcher.emit("inventory.changed");
            notify_discord_name(host.inventory().status().steamId64);

            const CurrencyDefinition& currency = display_currency();
            json::Value result = json::Value::object();
            result.set("name", shown);
            set_money(result, "charged", charged, currency);
            result.set("message", "You are now " + shown + "." +
                                      (charged > 0 ? " Paid " + format_currency_value(charged, currency) + "."
                                                   : std::string()));
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
