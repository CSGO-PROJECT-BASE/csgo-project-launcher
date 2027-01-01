// ---------------------------------------------------------------------------
// Tests for the shared pricing rules.
//
// The extraction itself was checked DIFFERENTIALLY against the rules cut out of
// gui_app.cpp, over 60,000 generated items with the real price tables loaded
// (docs/MIGRATION.md section 27). That harness cannot test the free helpers,
// though: both sides call the same wear_name_for_float, so mutating it moves
// both answers together and nothing disagrees.
//
// This suite is what pins those, and the boundaries and multipliers that a
// differential test can only say "unchanged" about.
//
// Build: cmake -DBUILD_BRIDGE_TESTS=ON, then run InventoryPricingTests.
// ---------------------------------------------------------------------------
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/client_state.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <string>

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}
static void same(const std::string& got, const std::string& want, const char* what)
{
    if (got != want) {
        std::printf("FAIL: %s -- got '%s', want '%s'\n", what, got.c_str(), want.c_str());
        ++failures;
    }
}

int main()
{
    using namespace cs;

    // -- wear buckets, at their exact boundaries --------------------------
    //
    // These are Steam's, and they are half-open: 0.07 is Minimal Wear, not
    // Factory New. Getting one wrong changes an item's market hash name, which
    // silently prices it as a different item.
    {
        same(wear_name_for_float(0.00F), "Factory New", "0.00");
        same(wear_name_for_float(0.0699F), "Factory New", "just under 0.07");
        same(wear_name_for_float(0.07F), "Minimal Wear", "exactly 0.07");
        same(wear_name_for_float(0.1499F), "Minimal Wear", "just under 0.15");
        same(wear_name_for_float(0.15F), "Field-Tested", "exactly 0.15");
        same(wear_name_for_float(0.3799F), "Field-Tested", "just under 0.38");
        same(wear_name_for_float(0.38F), "Well-Worn", "exactly 0.38");
        same(wear_name_for_float(0.4499F), "Well-Worn", "just under 0.45");
        same(wear_name_for_float(0.45F), "Battle-Scarred", "exactly 0.45");
        same(wear_name_for_float(1.00F), "Battle-Scarred", "1.00");
    }

    // -- the pattern-price wear multiplier ---------------------------------
    {
        // Monotonically non-increasing: a worse float is never worth more.
        double previous = 1e9;
        for (int step = 0; step <= 100; ++step) {
            const double multiplier = wear_multiplier_for_float(static_cast<float>(step) / 100.0F);
            check(multiplier <= previous + 1e-9, "the multiplier never rises with wear");
            check(multiplier > 0.0, "and never reaches zero");
            previous = multiplier;
        }
    }

    // -- souvenir multipliers ----------------------------------------------
    {
        // The tournament is what makes a souvenir valuable, so an old event
        // must be worth far more than a recent one.
        check(souvenir_tournament_multiplier(1) > souvenir_tournament_multiplier(15),
              "DreamHack 2013 beats Katowice 2019");
        check(souvenir_tournament_multiplier(15) > souvenir_tournament_multiplier(21),
              "Katowice 2019 beats Paris 2023");
        // An event this build has never heard of still gets a premium, because
        // a souvenir is worth more than its base skin whatever the event.
        check(souvenir_tournament_multiplier(9999) > 1.0, "an unknown event still lifts the price");
        check(souvenir_tournament_multiplier(0) > 1.0, "so does no event at all");
    }

    // -- name normalisation -------------------------------------------------
    {
        same(normalize_item_name_prefixes("\xE2\x98\x85 Karambit | Doppler"), "Karambit | Doppler",
             "the knife star is stripped");
        same(normalize_item_name_prefixes("StatTrak\xE2\x84\xA2 AK-47 | Redline"), "AK-47 | Redline",
             "StatTrak is stripped");
        same(normalize_item_name_prefixes("Souvenir AWP | Dragon Lore"), "AWP | Dragon Lore",
             "Souvenir is stripped");
        same(normalize_item_name_prefixes("\xE2\x98\x85 StatTrak\xE2\x84\xA2 Karambit | Fade"),
             "Karambit | Fade", "star AND StatTrak together");
        same(normalize_item_name_prefixes("AK-47 | Redline"), "AK-47 | Redline", "nothing to strip");
    }

    // -- URL encoding -------------------------------------------------------
    {
        same(url_encode_component("AK-47 | Redline"), "AK-47%20%7C%20Redline", "spaces and pipes");
        same(url_encode_component("Factory_New.item~1"), "Factory_New.item~1", "unreserved survive");
        same(url_encode_component("\xE2\x98\x85"), "%E2%98%85", "multibyte encodes per byte");
    }

    // -- currency -----------------------------------------------------------
    {
        const CurrencyDefinition* usd = find_currency("USD");
        check(usd != nullptr && usd->code == "USD", "USD exists");
        check(find_currency("ZZZ") == nullptr, "an unknown code is null, not a default");

        same(format_currency_value(123456, *usd), "$1,234.56", "thousands are grouped");
        same(format_currency_value(0, *usd), "$0.00", "zero");
        // Clamped rather than rendered as a negative price -- a price is never
        // below nothing, and "-$3.00" on an item card would be a bug on show.
        same(format_currency_value(-500, *usd), "$0.00", "negative clamps to zero");

        const CurrencyDefinition* jpy = find_currency("JPY");
        check(jpy != nullptr && jpy->decimals == 0, "JPY has no minor unit");
        if (jpy) {
            const std::string yen = format_currency_value(100000, *jpy);
            check(yen.find('.') == std::string::npos, "and so prints no decimal point");
        }

        same(format_usd_cents(5), "$0.05", "cents pad");
        same(format_usd_cents(100), "$1.00", "whole dollars");
    }

    // -- price keys ---------------------------------------------------------
    {
        InventoryPricing pricing;

        InventoryItem rifle;
        rifle.itemId = 4321;
        rifle.itemName = "AK-47 | Redline";
        rifle.itemType = InventoryItemType::Skin;
        rifle.floatValue = 0.20F;
        const std::string hash = pricing.market_hash_name(rifle);
        check(hash.find("Field-Tested") != std::string::npos, "the wear bucket is in the hash name");
        check(pricing.price_key(rifle).find(hash) == 0, "the key starts with the hash name");

        // StatTrak and Souvenir are different market items, so they must not
        // share a key with the plain version.
        InventoryItem st = rifle;
        st.statTrakCount = 0;
        check(pricing.price_key(st) != pricing.price_key(rifle), "StatTrak keys apart");

        InventoryItem souvenir = rifle;
        souvenir.souvenir = true;
        check(pricing.price_key(souvenir) != pricing.price_key(rifle), "Souvenir keys apart");

        // Two wears of the same skin are different items.
        InventoryItem worn = rifle;
        worn.floatValue = 0.90F;
        check(pricing.price_key(worn) != pricing.price_key(rifle), "wear keys apart");

        // With no tables loaded nothing is priced, and that is 0 rather than a
        // guess -- the caller queues a lookup instead.
        check(pricing.local_cents(rifle) == 0, "an unloaded table prices nothing");
        check(!pricing.loaded(), "and says it is not loaded");
    }

    // -- display value ------------------------------------------------------
    {
        InventoryPricing pricing;
        InventoryItem plain;
        plain.itemId = 10;
        plain.itemName = "AK-47 | Redline";
        plain.itemType = InventoryItemType::Skin;
        plain.floatValue = 0.20F;

        check(pricing.display_value_cents(plain, 10000) == 10000, "a plain skin is its base price");
        check(pricing.display_value_cents(plain, 0) == 0, "no base price means no value");

        // 20 Dec 2026: a StatTrak's base is already its StatTrak price (its
        // own sheet row, or CSFloat asked for the StatTrak name), so nothing
        // more is added here. It used to be +15% on top.
        InventoryItem st = plain;
        st.statTrakCount = 42;
        const long long stValue = pricing.display_value_cents(st, 10000);
        check(stValue == 10000, "a StatTrak base is not raised again");

        InventoryItem souvenir = plain;
        souvenir.souvenir = true;
        souvenir.tournamentEventId = 1;
        check(pricing.display_value_cents(souvenir, 10000) > stValue,
              "a 2013 souvenir is worth more than its base");
    }

    // -- offset pricing -----------------------------------------------------
    //
    // The shop stores an OFFSET and recomputes the money from the sheet on
    // every read, so these seven or eight lines decide what every case on the
    // shelf and in every flash round costs. The two bands have different
    // widths on purpose: ten percent lets an admin lean on a price, and
    // thirty-five lets a flash round be visibly cheaper, which is the only
    // reason a flash round exists.
    {
        // Clamping, at and either side of both bands.
        check(clamp_price_offset(0, kShopMaxOffsetPercent) == 0, "no nudge is no nudge");
        check(clamp_price_offset(10, kShopMaxOffsetPercent) == 10, "the shelf allows exactly +10");
        check(clamp_price_offset(11, kShopMaxOffsetPercent) == 10, "...and clamps +11");
        check(clamp_price_offset(-11, kShopMaxOffsetPercent) == -10, "...and -11");
        check(clamp_price_offset(35, kFlashMaxOffsetPercent) == 35, "a flash round allows -/+35");
        check(clamp_price_offset(36, kFlashMaxOffsetPercent) == 35, "...and clamps +36");
        check(clamp_price_offset(-36, kFlashMaxOffsetPercent) == -35, "...and -36");
        // A flash-sized nudge handed to the shelf's band is still the shelf's.
        check(clamp_price_offset(-35, kShopMaxOffsetPercent) == -10,
              "the band is the caller's, not the number's");

        // The arithmetic itself.
        check(offset_price_cents(1000, 0, kShopMaxOffsetPercent) == 1000, "0% is the sheet price");
        check(offset_price_cents(1000, 10, kShopMaxOffsetPercent) == 1100, "+10% of 1000");
        check(offset_price_cents(1000, -10, kShopMaxOffsetPercent) == 900, "-10% of 1000");
        check(offset_price_cents(1000, -35, kFlashMaxOffsetPercent) == 650, "-35% of 1000");
        check(offset_price_cents(1000, 35, kFlashMaxOffsetPercent) == 1350, "+35% of 1000");

        // Rounding is to the nearest cent, and 0.5 goes up.
        check(offset_price_cents(15, -35, kFlashMaxOffsetPercent) == 10,
              "-35% of 15 rounds 9.75 to 10");
        check(offset_price_cents(101, 35, kFlashMaxOffsetPercent) == 136,
              "+35% of 101 rounds 136.35 to 136");
        check(offset_price_cents(10, 5, kShopMaxOffsetPercent) == 11,
              "+5% of 10 rounds 10.5 up, not to even");

        check(offset_price_cents(14, -35, kFlashMaxOffsetPercent) == 9,
              "Kilowatt Case at -35% is 9c");

        // NOTHING PRICED EVER PRICES TO ZERO. The sheet's cheapest containers
        // are a couple of cents and the flash band takes a third off, so this
        // is the property that stops a discount becoming a button that gives
        // away inventory.
        //
        // Swept rather than spot-checked, and deliberately: the "never free"
        // floor in offset_price_cents is currently UNREACHABLE, because
        // rounding half-up already carries 1c at -35% to 1 rather than 0.
        // Asserting the floor directly would therefore be asserting nothing --
        // deleting it changes no result. What is worth guarding is the
        // guarantee, which a change from round-half-up to truncation would
        // break at exactly these small values, and this sweep would catch.
        bool everFree = false;
        for (long long sheet = 1; sheet <= 200 && !everFree; ++sheet) {
            for (int offset = -kFlashMaxOffsetPercent; offset <= kFlashMaxOffsetPercent; ++offset) {
                if (offset_price_cents(sheet, offset, kFlashMaxOffsetPercent) < 1) {
                    everFree = true;
                    break;
                }
            }
        }
        check(!everFree, "no priced container costs nothing, at any legal nudge");

        // An item the sheet cannot value is NOT free either -- it is not for
        // sale, and every caller reads 0 as "skip this row".
        check(offset_price_cents(0, -35, kFlashMaxOffsetPercent) == 0, "unpriced stays 0");
        check(offset_price_cents(-5, 0, kShopMaxOffsetPercent) == 0, "and so does nonsense");

        // -- no key surcharge (6 Nov 2026) --------------------------------------
        //
        // A weapon case sells at the sheet nudged by the offset and nothing
        // else: the £1.50 that sat on top of every keyed case from 12 Sep to
        // 6 Nov 2026 is gone. These pin the shop's and the flash round's
        // figures to the bare offset arithmetic, so a surcharge cannot creep
        // back in under another name without a test saying so.
        check(shop_price_cents(14, 0) == 14, "shelf: a case is the sheet, nothing on top");
        check(shop_price_cents(14, -10) == 13, "shelf: the offset moves the sheet figure alone");
        check(flash_price_cents(14, -35) == 9, "flash: -35% of the sheet, nothing on top");
        check(shop_price_cents(100, 10) == 110, "a capsule is the bare offset price");
        check(shop_price_cents(0, 0) == 0, "unpriced stays 0 (not for sale), never a key's worth");
        check(flash_price_cents(0, -35) == 0, "...on a flash round too");

        // -- stickers the sheet cannot value (6 Nov 2026) ----------------------
        //
        // The studio sells any sticker; one the sheet has no figure for goes
        // for a flat $5.00 instead of being refused. A priced sticker is the
        // sheet, untouched, however cheap: the flat price is a fallback, not
        // a floor.
        check(sticker_sale_cents(0) == kUnpricedStickerCents, "an unpriced sticker is the flat price");
        check(sticker_sale_cents(-1) == kUnpricedStickerCents, "...and so is nonsense from the sheet");
        check(sticker_sale_cents(3) == 3, "a priced sticker is the sheet, even under the flat price");
        check(sticker_sale_cents(123456) == 123456, "...and above it");
        check(kUnpricedStickerCents == 500, "the flat price is $5.00");
    }

    // -- pattern tiers (8 Nov 2026) -----------------------------------------
    //
    // assets/pattern_tiers.tsv: the badge for every pattern skin, tiered within
    // that one skin. The real file is used when the suite is run from the
    // launcher folder (PATTERN_TIERS_DIR or assets/), otherwise a small copy.
    {
        namespace fs = std::filesystem;
        fs::path dir = fs::temp_directory_path() / "cs_pattern_tier_test";
        fs::create_directories(dir);
        const char* real = std::getenv("PATTERN_TIERS_DIR");
        const fs::path realFile = fs::path(real != nullptr ? real : "assets") / "pattern_tiers.tsv";
        if (fs::exists(realFile)) {
            fs::copy_file(realFile, dir / "pattern_tiers.tsv", fs::copy_options::overwrite_existing);
        } else {
            std::ofstream out(dir / "pattern_tiers.tsv", std::ios::binary);
            out << "# test copy\r\n"
                << "seed\tAK-47 | Case Hardened\t1\tBlue gem\t151,661\r\n"
                << "seed\tAK-47 | Case Hardened\t3\tBlue gem\t661,555\r\n"
                << "seed\tAWP | PAW\t1\tGold cat\t41,350\r\n"
                << "seed\tGlock-18 | Moonrise\t1\tCentre star\t58,59\r\n"
                << "seed\tSpecialist Gloves | Crimson Kimono\t5\tMax red\t24,25\r\n"
                << "seed\tBayonet | Marble Fade\t1\tFire and Ice 1st max\t412\r\n"
                << "phase\t*\t1\tGem\tSapphire,Ruby,Black Pearl,Emerald\r\n"
                << "phase\t*\t3\tPhase 2 or 4\tPhase 2,Phase 4\r\n"
                << "phase\t*\t4\tPhase 1 or 3\tPhase 1,Phase 3\r\n"
                << "wear\tAWP | Asiimov\t1\tBlackiimov\t0.98-1.00\r\n"
                << "wear\tAWP | Asiimov\t4\tPseudo Blackiimov\t0.85-0.90\r\n"
                << "broken line\r\n";
        }
        InventoryPricing pricing;
        pricing.load(dir);

        const auto skin = [](const char* name, int seed) {
            InventoryItem item;
            item.itemId = 1000;
            item.itemName = name;
            item.itemType = InventoryItemType::Skin;
            item.floatValue = 0.20F;
            item.paintSeed = seed;
            return item;
        };
        const InventoryItem gem = skin("AK-47 | Case Hardened", 661);
        check(pricing.pattern_tier(gem) == 1, "AK 661 is a Tier 1 blue gem");
        same(pricing.pattern_tier_info(gem).label, "Blue gem", "...named Blue gem");
        InventoryItem stGem = skin("StatTrak\xE2\x84\xA2 AK-47 | Case Hardened", 661);
        stGem.statTrakCount = 3;
        check(pricing.pattern_tier(stGem) == 1, "a StatTrak copy has the same tier");
        check(pricing.pattern_tier(skin("AK-47 | Case Hardened", 555)) == 3, "AK 555 is Tier 3");
        check(pricing.pattern_tier(skin("AK-47 | Case Hardened", 6)) == 0,
              "a listed skin on an ordinary pattern has no badge (no price based guess)");
        const InventoryItem paw = skin("AWP | PAW", 41);
        check(pricing.pattern_tier(paw) == 1, "AWP PAW 41 is Tier 1");
        same(pricing.pattern_tier_info(paw).label, "Gold cat", "...the gold cat");
        // No explicit seed: the one the game derives from the item id.
        InventoryItem moon = skin("Glock-18 | Moonrise", 0);
        moon.itemId = 57;  // (57 % 1000) + 1 = 58
        check(pricing.pattern_tier(moon) == 1, "a derived seed is looked up too");
        check(pricing.pattern_tier(skin("\xE2\x98\x85 Specialist Gloves | Crimson Kimono", 24)) == 5,
              "gloves with the star, Tier 5");
        check(pricing.pattern_tier(skin("\xE2\x98\x85 Bayonet | Marble Fade", 412)) == 1, "Bayonet 1st max Fire and Ice");
        check(pricing.pattern_tier(skin("AK-47 | Redline", 661)) == 0, "a skin with no special patterns has none");

        // Dopplers: the phase, from the name or from the paint kit.
        check(pricing.pattern_tier(skin("\xE2\x98\x85 Karambit | Doppler (Sapphire)", 5)) == 1, "Sapphire is Tier 1");
        check(pricing.pattern_tier(skin("Bayonet | Doppler (CS2) (Phase 1)", 5)) == 4, "CS2 Phase 1 is Tier 4");
        check(pricing.pattern_tier(skin("Bayonet | Gamma Doppler (CS2) (Emerald)", 5)) == 1, "Emerald is Tier 1");
        InventoryItem byKit = skin("Karambit | Doppler", 5);
        byKit.paintKit = 419;
        check(pricing.pattern_tier(byKit) == 3, "paint kit 419 is Phase 2, Tier 3");
        byKit.paintKit = 617;
        check(pricing.pattern_tier(byKit) == 1, "paint kit 617 is a Black Pearl");

        // Wear: the Blackiimov.
        InventoryItem asiimov = skin("AWP | Asiimov", 1);
        asiimov.floatValue = 0.99F;
        check(pricing.pattern_tier(asiimov) == 1, "0.99 Asiimov is a Tier 1 Blackiimov");
        asiimov.floatValue = 1.00F;
        check(pricing.pattern_tier(asiimov) == 1, "1.00 is included in the top band");
        asiimov.floatValue = 0.86F;
        check(pricing.pattern_tier(asiimov) == 4, "0.86 is a Tier 4 pseudo Blackiimov");
        asiimov.floatValue = 0.50F;
        check(pricing.pattern_tier(asiimov) == 0, "an ordinary Asiimov has no badge");

        InventoryItem sticker;
        sticker.itemName = "Sticker | Crown (Foil)";
        sticker.itemType = InventoryItemType::Sticker;
        check(pricing.pattern_tier(sticker) == 0, "stickers never get a pattern badge");
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }

    // -- CS2 looks are worth the stock item (11 Nov 2026) --------------------
    //
    // "Karambit | Doppler (CS2) (Phase 2)" and "Karambit | Doppler Phase 2
    // (CS2)" are the stock Phase 2 Karambit with a newer look. Before this they
    // had no price at all, so they could not be quick sold.
    {
        namespace fs = std::filesystem;
        fs::path dir = fs::temp_directory_path() / "cs_cs2_price_test";
        fs::create_directories(dir);
        {
            std::ofstream sheet(dir / "price_sheet.tsv", std::ios::binary);
            sheet << "DOPPLER|507|419\t150000\n"
                  << "DOPPLER|507|568\t900000\n"
                  << "\xE2\x98\x85 Karambit | Fade (Factory New)\t200000\n";
        }
        InventoryPricing pricing;
        pricing.load(dir);

        InventoryItem stock;
        stock.itemName = "Karambit | Doppler (Phase 2)";
        stock.rarity = RarityTier::Extraordinary;
        stock.paintKit = 419;
        stock.floatValue = 0.01F;
        check(pricing.local_cents(stock) == 150000, "the stock Phase 2 Karambit is priced");

        InventoryItem other = stock;
        other.itemName = "Karambit | Doppler (CS2) (Phase 2)";
        other.paintKit = 3001;
        check(pricing.local_cents(other) == 150000, "the CS2 Phase 2 Karambit is worth the stock one");

        InventoryItem rolled = stock;
        rolled.itemName = "Karambit | Doppler Phase 2 (CS2)";
        rolled.paintKit = 3001;
        check(pricing.local_cents(rolled) == 150000, "and so is the rolled spelling");
        check(pricing.price_key(rolled) == pricing.price_key(stock), "both share the stock price key");

        InventoryItem emerald = stock;
        emerald.itemName = "Karambit | Gamma Doppler Emerald (CS2)";
        emerald.paintKit = 3014;
        check(pricing.local_cents(emerald) == 900000, "a CS2 Emerald is worth the stock Emerald");

        InventoryItem mapped;
        check(cs2_item_priced_as(rolled, mapped) && mapped.itemName == "Karambit | Doppler (Phase 2)" &&
                  mapped.paintKit == 419,
              "the rolled spelling maps to the stock name and paint kit");
        check(!cs2_item_priced_as(stock, mapped), "a stock item is left alone");

        // A StatTrak Doppler: the market has no StatTrak price per phase, so
        // the knife rule, 1.35 times the phase's own price (20 Dec 2026).
        InventoryItem statTrak = rolled;
        statTrak.statTrakCount = 3;
        check(pricing.local_cents(statTrak) == std::llround(150000 * 1.35),
              "a StatTrak CS2 Phase 2 is the stock phase times 1.35");
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }

    // -- StatTrak at market prices (20 Dec 2026) -----------------------------
    //
    // the owner: StatTrak prices from CSFloat. CSFloat live comes first
    // (live_price_first); the local price is its own "StatTrak(TM) <name>" row,
    // as CSFloat priced it, cheaper than the normal one or many times dearer.
    // With no row, the normal row times 1.50 for guns, 1.35 for knives.
    // Gloves and souvenirs are never priced as StatTrak.
    {
        namespace fs = std::filesystem;
        fs::path dir = fs::temp_directory_path() / "cs_stattrak_price_test";
        fs::create_directories(dir);
        {
            std::ofstream sheet(dir / "price_sheet.tsv", std::ios::binary);
            sheet << "AK-47 | Redline (Field-Tested)\t1000\r\n"
                  << "StatTrak\xE2\x84\xA2 AK-47 | Redline (Field-Tested)\t2300\r\n"
                  << "AK-47 | Redline (Minimal Wear)\t2000\r\n"
                  << "M4A1-S | Flashback (Factory New)\t5000\r\n"
                  << "StatTrak\xE2\x84\xA2 M4A1-S | Flashback (Factory New)\t800\r\n"
                  << "\xE2\x98\x85 Karambit | Fade (Factory New)\t100000\r\n"
                  << "\xE2\x98\x85 StatTrak\xE2\x84\xA2 Karambit | Fade (Factory New)\t130000\r\n"
                  << "\xE2\x98\x85 Karambit | Slaughter (Factory New)\t50000\r\n"
                  << "\xE2\x98\x85 Karambit\t60000\r\n"
                  << "\xE2\x98\x85 StatTrak\xE2\x84\xA2 Karambit\t70000\r\n"
                  << "GLOVE|10006|Field-Tested\t30000\r\n"
                  << "AWP | Asiimov (Field-Tested)\t9000\r\n"
                  << "\xE2\x98\x85 Bayonet | Night (Field-Tested)\t10000\r\n"
                  << "\xE2\x98\x85 StatTrak\xE2\x84\xA2 Bayonet | Night (Field-Tested)\t9000\r\n"
                  << "AWP | Gungnir (Factory New)\t100\r\n"
                  << "StatTrak\xE2\x84\xA2 AWP | Gungnir (Factory New)\t900\r\n"
                  << "AK-47 | Case Hardened (Field-Tested)\t20000\r\n"
                  << "StatTrak\xE2\x84\xA2 AK-47 | Case Hardened (Field-Tested)\t30000\r\n";
            std::ofstream rows(dir / "pattern_prices.tsv", std::ios::binary);
            rows << "AK-47 | Case Hardened\t661\t100000\r\n";
        }
        InventoryPricing pricing;
        pricing.load(dir);
        const auto skin = [](const char* name, float wear, int kills) {
            InventoryItem item;
            item.itemId = 77;
            item.itemName = name;
            item.itemType = InventoryItemType::Skin;
            item.floatValue = wear;
            item.statTrakCount = kills;
            return item;
        };
        const auto knife = [&skin](const char* name, float wear, int kills) {
            InventoryItem item = skin(name, wear, kills);
            item.rarity = RarityTier::Extraordinary;
            return item;
        };

        InventoryItem redline = skin("AK-47 | Redline", 0.20F, 5);
        same(pricing.stattrak_sheet_key(redline), "StatTrak\xE2\x84\xA2 AK-47 | Redline (Field-Tested)",
             "a StatTrak's own row is its full market name");
        check(pricing.local_cents(redline) == 2300, "a StatTrak with a row takes that row");
        check(pricing.local_cents(skin("AK-47 | Redline", 0.20F, -1)) == 1000, "the normal one keeps the normal row");
        check(pricing.display_value_cents(redline, pricing.local_cents(redline)) == 2300,
              "and nothing is added on top");
        check(pricing.local_cents(skin("AK-47 | Redline", 0.10F, 0)) == 3000,
              "no StatTrak row: a gun is the normal row times 1.50");
        check(pricing.local_cents(skin("AK-47 | Redline", 0.60F, 0)) == 0, "no row at all: no price, no guess");
        check(pricing.local_cents(skin("M4A1-S | Flashback", 0.01F, 0)) == 800,
              "a StatTrak row under the normal row stands (no floor)");
        check(pricing.local_cents(knife("Bayonet | Night", 0.20F, 0)) == 9000,
              "a StatTrak knife cheaper than the normal one keeps its own price");
        check(pricing.local_cents(skin("AWP | Gungnir", 0.01F, 0)) == 900, "nine times the normal row stands (no cap)");
        check(pricing.live_price_first(redline) && pricing.live_price_first(skin("AK-47 | Redline", 0.60F, 0)),
              "a StatTrak asks CSFloat first, row or not");
        check(pricing.live_price_first(skin("AK-47 | Redline", 0.20F, -1)), "a normal skin asks the market first too (20 Dec 2026, everything)");
        check(pricing.local_cents(knife("Karambit | Fade", 0.01F, 0)) == 130000, "a StatTrak knife takes its row");
        check(pricing.local_cents(knife("Karambit | Slaughter", 0.01F, 0)) == 67500,
              "no StatTrak row: a knife is the normal row times 1.35");
        check(pricing.local_cents(knife("Karambit", 0.5F, 0)) == 70000, "a StatTrak vanilla knife takes its row");

        InventoryItem gloves = skin("Sport Gloves | Vice", 0.20F, 0);
        gloves.rarity = RarityTier::Extraordinary;
        gloves.paintKit = 10006;
        check(!pricing.stattrak_priced(gloves) && pricing.stattrak_sheet_key(gloves).empty(),
              "gloves are never priced as StatTrak");
        check(pricing.local_cents(gloves) == 30000, "so a glove with a stray count keeps its price");

        InventoryItem souvenir = skin("AWP | Asiimov", 0.20F, 0);
        souvenir.souvenir = true;
        check(!pricing.stattrak_priced(souvenir), "a souvenir is not priced as StatTrak");

        InventoryItem caseHardened = skin("AK-47 | Case Hardened", 0.20F, 0);
        caseHardened.paintSeed = 661;
        InventoryItem plainCh = caseHardened;
        plainCh.statTrakCount = -1;
        const long long plainPattern = pricing.local_cents(plainCh);
        check(plainPattern > 20000, "the pattern row prices the plain 661");
        check(pricing.local_cents(caseHardened) == std::llround(plainPattern * 1.5),
              "a StatTrak 661 gets the same premium as its sheet rows (30000 / 20000)");
        check(!pricing.live_price_first(caseHardened), "a StatTrak with a pattern price keeps the pattern price first");
        check(!pricing.stattrak_priced(gloves) || !pricing.live_price_first(gloves), "gloves never ask CSFloat first");

        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }

    // -- souvenir stickers (12 Nov 2026) -------------------------------------
    //
    // EMS One 2014 souvenirs come with Katowice 2014 foil team stickers that
    // were never sold on their own, so the sheet only has guesses for them
    // (Titan Foil at $174,157). Thirty packages "returned" 4314%. The stickers
    // a souvenir comes with now add nothing, the tournament multiplier scales
    // the gun only, and a sticker a player adds still counts.
    {
        namespace fs = std::filesystem;
        fs::path dir = fs::temp_directory_path() / "cs_souvenir_sticker_test";
        fs::create_directories(dir);
        {
            std::ofstream sheet(dir / "price_sheet.tsv", std::ios::binary);
            sheet << "Sticker | Titan (Holo) | Katowice 2014\t7384768\n"
                  << "Sticker | Titan (Foil) | Katowice 2014\t17415798\n"
                  << "Sticker | Gold ESL Wolf (Foil) | Katowice 2014\t53959\n"
                  << "Nova | Sand Dune (Battle-Scarred)\t1\n";
        }
        InventoryPricing pricing;
        pricing.load(dir);

        InventoryItem nova;
        nova.itemName = "Nova | Sand Dune";
        nova.itemType = InventoryItemType::Skin;
        nova.floatValue = 0.50F;
        nova.souvenir = true;
        nova.tournamentEventId = 3;
        nova.stickerKits = {96, 99};  // Titan (Foil), Gold ESL Wolf (Foil)

        check(pricing.display_value_cents(nova, 1) == 12, "a souvenir's own stickers add nothing, the gun is 1 x 12");

        InventoryItem added = nova;
        added.stickerKits = {96, 99, 76};  // plus a Titan (Holo) the player put on
        check(pricing.display_value_cents(added, 1) == 12 + std::llround(7384768 * 0.05),
              "a sticker a player adds to a souvenir still counts");

        InventoryItem otherEvent = nova;
        otherEvent.tournamentEventId = 4;  // a Cologne 2014 souvenir wearing Katowice foils
        check(pricing.display_value_cents(otherEvent, 1) ==
                  std::llround(8.5) + std::llround(17415798 * 0.05) + std::llround(53959 * 0.05),
              "another tournament's stickers are not the souvenir's own");

        InventoryItem crafted = nova;
        crafted.souvenir = false;
        crafted.tournamentEventId = 0;
        check(pricing.display_value_cents(crafted, 1) ==
                  1 + std::llround(17415798 * 0.05) + std::llround(53959 * 0.05),
              "a normal gun keeps the sticker's own price");


        InventoryItem bare = nova;
        bare.stickerKits.clear();
        check(pricing.display_value_cents(bare, 10000) == 120000, "the EMS One multiplier still lifts the gun");
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }

    // -- skins whose finish name has a type word in it (11 Nov 2026) --------
    {
        check(inventory_item_type_from_name("MP5-SD | Agent") == InventoryItemType::Skin, "MP5-SD Agent is a skin");
        check(inventory_item_type_from_name("Specialist Gloves | Field Agent") == InventoryItemType::Skin, "Field Agent gloves are a skin");
        check(inventory_item_type_from_name("Desert Eagle | Calligraffiti") == InventoryItemType::Skin, "Calligraffiti is a skin");
        check(inventory_item_type_from_name("StatTrak\xE2\x84\xA2 MP5-SD | Agent") == InventoryItemType::Skin, "and with StatTrak");
        check(inventory_item_type_from_name("Special Agent Ava | FBI") == InventoryItemType::Agent, "a real agent is still an agent");
        check(inventory_item_type_from_name("Sealed Graffiti | Blood Boiler") == InventoryItemType::Graffiti, "a real graffiti is still a graffiti");
        check(inventory_item_type_from_name("Sticker | Titan | Katowice 2014") == InventoryItemType::Sticker, "a sticker is still a sticker");
        InventoryItem saved;
        saved.itemName = "MP5-SD | Agent";
        saved.itemType = InventoryItemType::Agent;  // as an older build saved it
        check(effective_item_type(saved) == InventoryItemType::Skin, "a skin saved as an agent reads back as a skin");
    }

    // -- tiered patterns are priced too (6 Dec 2026) -------------------------
    //
    // A pattern with a badge but no row of its own in pattern_prices.tsv was
    // priced as a normal skin (every blue gem Nomad). A row worth less than the
    // normal skin is a mistake and is not used.
    {
        namespace fs = std::filesystem;
        fs::path dir = fs::temp_directory_path() / "cs_pattern_tier_price_test";
        fs::create_directories(dir);
        {
            std::ofstream sheet(dir / "price_sheet.tsv", std::ios::binary);
            sheet << "\xE2\x98\x85 Nomad Knife | Case Hardened (Factory New)\t17498\r\n"
                  << "\xE2\x98\x85 Nomad Knife | Case Hardened (Field-Tested)\t9132\r\n"
                  << "AK-47 | Case Hardened (Factory New)\t44294\r\n"
                  << "AK-47 | Case Hardened (Field-Tested)\t20445\r\n"
                  << "AWP | PAW (Field-Tested)\t900\r\n";
            std::ofstream rows(dir / "pattern_prices.tsv", std::ios::binary);
            rows << "# test copy\r\n"
                 << "AK-47 | Case Hardened\t179\t299000\r\n"
                 << "AK-47 | Case Hardened\t172\t22500\r\n"
                 << "AK-47 | Case Hardened\t6\t22500\r\n";
            std::ofstream tiers(dir / "pattern_tiers.tsv", std::ios::binary);
            tiers << "# test copy\r\n"
                  << "seed\tNomad Knife | Case Hardened\t1\tBlue gem\t577,456\r\n"
                  << "seed\tNomad Knife | Case Hardened\t2\tBlue gem\t210\r\n"
                  << "seed\tAK-47 | Case Hardened\t1\tBlue gem\t179,387\r\n"
                  << "seed\tAK-47 | Case Hardened\t3\tBlue gem\t172\r\n"
                  << "seed\tAWP | PAW\t1\tGold cat\t41\r\n"
                  << "phase\t*\t1\tGem\tSapphire,Ruby\r\n";
        }
        InventoryPricing pricing;
        pricing.load(dir);
        const auto skin = [](const char* name, int seed, float wear) {
            InventoryItem item;
            item.itemId = 1000;
            item.itemName = name;
            item.itemType = InventoryItemType::Skin;
            item.floatValue = wear;
            item.paintSeed = seed;
            return item;
        };
        const char* nomad = "\xE2\x98\x85 Nomad Knife | Case Hardened";
        check(pricing.local_cents(skin(nomad, 577, 0.03F)) == 17498 * 8, "a T1 Nomad with no row is 8x the normal price");
        check(pricing.local_cents(skin(nomad, 456, 0.20F)) == 9132 * 8, "...at its own wear");
        check(pricing.local_cents(skin(nomad, 210, 0.20F)) == 9132 * 4, "a T2 Nomad is 4x");
        check(pricing.local_cents(skin(nomad, 6, 0.20F)) == 9132, "an ordinary Nomad keeps the normal price");
        InventoryItem stNomad = skin(nomad, 577, 0.03F);
        stNomad.itemName = "\xE2\x98\x85 StatTrak\xE2\x84\xA2 Nomad Knife | Case Hardened";
        check(pricing.local_cents(stNomad) == 17498 * 8, "StatTrak finds the same tier");
        check(pricing.local_cents(skin("AK-47 | Case Hardened", 179, 0.20F)) == std::llround(299000 * 0.84),
              "a real row still sets the price (AK 179)");
        check(pricing.local_cents(skin("AK-47 | Case Hardened", 387, 0.03F)) == 44294 * 8, "AK 387 has no row: 8x");
        check(pricing.local_cents(skin("AK-47 | Case Hardened", 172, 0.03F)) == 44294 * 2,
              "a row below the normal price is not used: the T3 price instead");
        check(pricing.local_cents(skin("AK-47 | Case Hardened", 6, 0.03F)) == 44294,
              "a too-low row on an ordinary pattern falls back to the normal price");
        check(pricing.local_cents(skin("AWP | PAW", 41, 0.20F)) == 900 * 8, "a gold cat PAW is priced by tier too");
        InventoryItem derived = skin("AWP | PAW", 0, 0.20F);
        derived.itemId = 40;  // the game's seed is (id % 1000) + 1 = 41
        check(pricing.local_cents(derived) == 900 * 8, "a derived pattern number is looked up too");
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }

    std::printf(failures ? "FAILURES: %d\n" : "ALL OK\n", failures);
    return failures != 0;
}
