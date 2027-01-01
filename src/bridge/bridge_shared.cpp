// ---------------------------------------------------------------------------
// Small helpers the bridge command files share: money, Steam ids, request keys, season numbers.
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// ---------------------------------------------------------------------------
// Money on the bridge.
//
// The wallet stopped being an abstract counter and became money, denominated
// in the same US cents the price sheet is. Two things follow, and both are
// enforced here rather than trusted to each page:
//
//  1. WHAT THE PLAYER SEES is converted at display time, by exactly the code
//     that converts skin prices. The stored balance never changes when they
//     change the currency picker; only this conversion does.
//
//  2. THE PAGE NEVER FORMATS MONEY. It gets the canonical cents for the one
//     piece of arithmetic it legitimately does -- can this player afford
//     this? -- and a finished string for everything it draws. A second
//     formatter in TypeScript is a second answer to "what does £ 1234.5 look
//     like", and the launcher already has three too many of those.
// ---------------------------------------------------------------------------

// The player's display currency: the setting the Settings panel writes and the
// inventory grid already reads. Empty in the config means "follow the machine",
// which is a real state and not a synonym for USD.
const CurrencyDefinition& display_currency()
{
    const std::map<std::string, std::string> config = read_launcher_config(controller_config_path());
    const auto found = config.find("currency");
    std::string code = found == config.end() ? std::string() : found->second;
    if (code.empty()) {
        code = default_currency_code();
    }
    const CurrencyDefinition* currency = find_currency(code);
    if (currency == nullptr) {
        // A machine reporting a currency the launcher holds no rate for. USD
        // is the least surprising fallback for a community that prices in it,
        // and this lookup cannot fail -- it is the first row of the table.
        currency = find_currency("USD");
    }
    return *currency;
}

/**
 * The display currency itself: code, symbol, rate and decimals.
 *
 * Sent ONLY to pages that must derive an amount the launcher cannot know in
 * advance -- the shop's confirm dialog computes "after this purchase" and "you
 * are N short", and neither is a figure any command could have precomputed.
 *
 * The page formats those with ui/src/money.ts, which is a deliberate,
 * line-by-line mirror of format_currency_value. Two implementations of one
 * algorithm is a cost; two DIFFERENT algorithms is a launcher that writes the
 * same amount two ways on one screen, which is what it had before.
 *
 * inventory/currencies still withholds all of this. Picking a currency and
 * doing arithmetic in one are different privileges.
 */
json::Value currency_json(const CurrencyDefinition& currency)
{
    json::Value value = json::Value::object();
    value.set("code", currency.code);
    value.set("symbol", currency.symbol);
    value.set("rateFromUsd", currency.rateFromUsd);
    value.set("decimals", currency.decimals);
    return value;
}

// Sets `key`Cents (canonical, for arithmetic) and `key` (formatted, for
// display) together, so it is impossible to send one without the other.
void set_money(json::Value& target, const char* key, long long cents,
               const CurrencyDefinition& currency)
{
    target.set(std::string(key) + "Cents", cents);
    target.set(key, format_currency_value(cents, currency));
}

// ---------------------------------------------------------------------------
// The purchase's request key (7 Oct 2026).
//
// The shop page sends `requestKey` with "shop/purchase": one key per press of
// Buy, kept for as long as the dialog stays on the same item and count. The host already answers a repeat
// of a purchase without charging again -- but only if the repeat carries the
// SAME per-unit keys (`uid=` lines, exactly 32 characters each; see
// inventory_manager: mint_purchase). This side used to make fresh random keys
// on every press, so a press after a timed-out answer bought a second time.
//
// So the unit keys are now worked out FROM the request key: the same press
// repeated gives the same 32 characters for every unit, and the host replays.
// The item, the flash round and the count are mixed in, so a key that somehow
// came back with a different order cannot be answered with the old order's
// items. The account is mixed in so two players can never land on one key.
// ---------------------------------------------------------------------------

// Letters, digits, hyphen and underscore, 1 to 64 of them. The page's own
// keys are 32 hex characters; anything else did not come from the page.
bool valid_request_key(const std::string& key)
{
    if (key.empty() || key.size() > 64) {
        return false;
    }
    for (const unsigned char c : key) {
        if (!(std::isalnum(c) || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

// One unit's 32 character key. With no request key (an older page) it is a
// fresh random one, which is what every purchase used to send.
std::string purchase_unit_uid(const std::string& requestKey, unsigned long long steamId,
                              long long defIndex, unsigned long long flashId, long long quantity,
                              long long unitIndex)
{
    if (requestKey.empty()) {
        return generate_client_uid();
    }
    const std::string material = requestKey + '|' + std::to_string(steamId) + '|' +
                                 std::to_string(defIndex) + '|' + std::to_string(flashId) + '|' +
                                 std::to_string(quantity) + '|' + std::to_string(unitIndex);
    // Two 64-bit FNV-1a passes from different starting values, each finished
    // with a mixing step. Not a secret and not a signature: only a stable,
    // well spread name for "unit N of this press".
    const auto pass = [&material](unsigned long long hash) {
        for (const unsigned char c : material) {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
        hash ^= hash >> 33;
        hash *= 0xff51afd7ed558ccdULL;
        hash ^= hash >> 33;
        hash *= 0xc4ceb9fe1a85ec53ULL;
        hash ^= hash >> 33;
        return hash;
    };
    char text[40];
    std::snprintf(text, sizeof(text), "%016llx%016llx", pass(14695981039346656037ULL),
                  pass(0x9e3779b97f4a7c15ULL));
    return std::string(text, 32);
}

// ---------------------------------------------------------------------------
// Telling one container from another.
//
// THE ITEM CATALOG CANNOT DO THIS. Every container in the game -- weapon cases,
// sticker capsules, autograph capsules, souvenir packages, music kit boxes,
// pin capsules, graffiti boxes, patch packs, gift parcels -- sits in one flat
// "Cases" collection with no field separating them. That is why the built-in
// shelf above carries a hand-typed `kind`, and why the randomiser has to work
// this out from names.
//
// The rule is EXCLUSION, not a search for the word "Capsule". Looking for that
// word is the obvious approach and it is wrong: the tournament capsules from
// 2014 to 2020 do not contain it anywhere. "EMS Katowice 2014 Legends" and
// "Boston 2018 Minor Challengers" are sticker capsules, and a rule built on
// the word silently drops thirty-six of the most recognisable containers in
// the game.
// ---------------------------------------------------------------------------

/**
 * The last container Counter-Strike: Global Offensive shipped.
 *
 * Container defIndexes are issued in release order, which makes them a far
 * better era test than reading a year out of a name -- half of these capsules
 * carry no year at all ("Halo Capsule", "Espionage Sticker Capsule", "Sticker
 * Capsule 2"), and some that do carry one are re-releases that shipped years
 * later. The boundary is a fact about the catalog rather than a guess:
 *
 *     4890-4892  Paris 2023 Legends / Challengers / Contenders  <- last CS:GO major
 *     4901-4903  Paris 2023 autograph capsules                  <- ...and its autographs
 *     4904       Kilowatt Case                                  <- first CS2 case
 *     4905       Ambush Sticker Capsule                         <- first CS2 capsule
 *     4923       Copenhagen 2024 Legends Sticker Capsule        <- first CS2 major
 *
 * Anything at or below this shipped before Counter-Strike 2. It also correctly
 * excludes the Warhammer 40,000 faction capsules (7011-7017), which look like
 * siblings of the 2021 "Warhammer 40,000 Sticker Capsule" (4616) by name and
 * are in fact a CS2-era re-release -- a mistake no year-parsing rule avoids.
 *
 * The constant itself lives in season_rewards.hpp (kLastCsgoDefIndex), where
 * the end-of-season reward pool can reach it too; the ladder stays here.
 */

// ---------------------------------------------------------------------------
// Telling one container from another.
//
// THE ITEM CATALOG CANNOT DO THIS. Every container in the game -- weapon cases,
// sticker capsules, autograph capsules, souvenir packages, music kit boxes,
// pin capsules, graffiti boxes, patch packs, gift parcels -- sits in one flat
// "Cases" collection with no field separating them. That is why the built-in
// shelf carries a hand-typed `kind`, and why the randomiser has to work this
// out from names.
//
// THE RULES MOVED. They now live in season_rewards.hpp, because the end-of-
// season reward pool needs the same question answered and the answer is
// subtle enough -- the rule is EXCLUSION, not a search for the word "Capsule",
// and thirty-six tournament capsules do not contain that word at all -- that a
// second copy would have drifted within a month. These two names are kept as
// the shop's own vocabulary; the answers are one implementation.
// ---------------------------------------------------------------------------

bool is_sticker_container(std::string_view name) { return is_sticker_container_name(name); }

bool is_weapon_case(std::string_view name) { return is_weapon_case_name(name); }

// A Steam id as it arrives from the page: digits only, and never trusted as a
// number. std::strtoull would happily accept "12abc" and "  -1", and a
// relationship command is not the place to be relaxed about its one parameter.
// A value going into a coordinator "key=value\n" body.
//
// The bodies are line-oriented, so a newline anywhere in a value does not
// corrupt it -- it FORGES the next field. Personas come out of the community
// database and map names come off the wire, so neither is this process's own
// text, and neither gets to decide how many fields a request has.
std::string sanitize_field_value(std::string value)
{
    for (char& character : value) {
        if (character == '\r' || character == '\n') {
            character = ' ';
        }
    }
    return value;
}

unsigned long long parse_steam_id(const std::string& text)
{
    if (text.empty() || text.size() > 20) {
        return 0;
    }
    for (const char character : text) {
        if (character < '0' || character > '9') {
            return 0;
        }
    }
    try {
        return std::stoull(text);
    } catch (const std::exception&) {
        // Out of range for 64 bits. Not an id this backend has ever issued.
        return 0;
    }
}

// Internal season numbers as a JSON array, for a page's season picker.
//
// The NUMBERS go on the wire, never the labels: "Season 1" is the display of
// internal season 9 (see season.hpp), and putting the display number on the
// wire is how a page ends up asking the host for a season that does not exist.
// The page names them with seasonName() from its own mirror of season.hpp.
json::Value season_numbers_json(const std::vector<int>& seasons)
{
    json::Value out = json::Value::array();
    for (const int number : seasons) {
        out.push_back(json::Value(static_cast<long long>(number)));
    }
    return out;
}

// The next rank bar (23 Dec 2026). "ladder": every rank and the rating it
// starts at, lowest first, from cs::rank_ladder, which reads the one rule the
// host names ranks by, so the launcher never keeps a second list of its own.
void set_rank_ladder(json::Value& target)
{
    json::Value out = json::Value::array();
    for (const RankStep& step : rank_ladder()) {
        json::Value one = json::Value::object();
        one.set("tier", step.tier);
        one.set("from", static_cast<long long>(step.from));
        out.push_back(std::move(one));
    }
    target.set("ladder", std::move(out));
}

// The Stats page's 5v5 / Wingman switch (14 Nov 2026): "5v5", "wingman", or
// empty for every map together. Only those two words ever reach a URL.
std::string stats_mode_param(const json::Value& params)
{
    const std::string mode = params["mode"].as_string();
    return mode == "wingman" ? std::string("wingman") : mode == "5v5" ? std::string("5v5") : std::string();
}

}  // namespace bridge
}  // namespace cs
