// ---------------------------------------------------------------------------
//
// 19 Dec 2026. The question goes to the community host (InventoryManager::skin_database), which asks
// the website; nothing is kept here. The page gets each skin in the same shape as a trade item, so
// the launcher's own pictures, stickers and 3D preview work on it.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "csgo_project/skin_database_host.hpp"

#include <optional>

namespace cs {
namespace bridge {

namespace {

struct SkinDatabaseReply {
    std::string code;  // empty when it worked
    json::Value data;
};

// Asks the host something for the Skin Database page.
SkinDatabaseReply ask_skin_database(AppHost& host, const std::string& path, const json::Value& query)
{
    SkinDatabaseReply reply;
    const std::string queryJson = query.is_object() ? query.serialize() : std::string();
    std::string text;
    std::string error;
    const int asked = host.inventory().skin_database(path, queryJson, reply.code, text, error);
    if (asked == 0) {
        // A host from before this page does not know the action.
        reply.code = error.find("Unknown action") != std::string::npos ? "not_set_up" : "offline";
        log_info("inventory", "skin database: " + error);
        return reply;
    }
    if (asked < 0) {
        const InventoryManager::Status status = host.inventory().status();
        if (status.backendMode != InventoryManager::BackendMode::HostDatabase || status.steamId64 == 0) {
            reply.code = "offline";
            return reply;
        }
        // This launcher is the host: the same question without the trip.
        const std::string lines = "\n" + skin_database_host::ask(host, status.steamId64, path, queryJson);
        const auto line = [&lines](const std::string& key) {
            const std::size_t at = lines.find("\n" + key + "=");
            if (at == std::string::npos) {
                return std::string();
            }
            const std::size_t start = at + key.size() + 2;
            return lines.substr(start, lines.find('\n', start) - start);
        };
        reply.code = line("code");
        text = line("data");
    }
    if (reply.code.empty()) {
        std::string parseError;
        reply.data = json::parse(text, parseError);
        if (!parseError.empty() || !reply.data.is_object()) {
            reply.code = "offline";
        }
    }
    return reply;
}

// Pictures only ever come from Steam's own servers, the ones the page is allowed to show
// (ui/index.html img-src). Anything else is left out and the launcher's own picture is used.
std::string steam_picture(const json::Value& value)
{
    const std::string& url = value.as_string();
    for (const char* allowed : {"https://cdn.steamstatic.com/", "https://community.akamai.steamstatic.com/",
                                "https://community.cloudflare.steamstatic.com/"}) {
        if (url.rfind(allowed, 0) == 0) {
            return url;
        }
    }
    return std::string();
}

// The skin's rarity, or nothing when neither the website nor the launcher knows it; the page then
// shows none, rather than a wrong one.
std::optional<RarityTier> rarity_of(const std::string& slug, const std::string& name)
{
    // The launcher's own list first for Contraband (the M4A4 | Howl). The website called it
    // "consumer" or "contraband" until its rarity fix of 19 Dec 2026, and called knives and gloves
    // "contraband" too. So any other "contraband" is gold, and this is right with both websites.
    const auto entry = catalog_by_exact_name().find(name);
    const bool known = entry != catalog_by_exact_name().end();
    if (known && entry->second->rarity == RarityTier::Contraband) return RarityTier::Contraband;
    if (slug == "gold" || slug == "contraband") return RarityTier::Extraordinary;
    if (slug == "covert") return RarityTier::Covert;
    if (slug == "classified") return RarityTier::Classified;
    if (slug == "restricted") return RarityTier::Restricted;
    if (slug == "mil-spec") return RarityTier::MilSpec;
    if (slug == "industrial") return RarityTier::Industrial;
    if (slug == "consumer") return RarityTier::Consumer;
    if (known) return entry->second->rarity;
    return std::nullopt;
}

// Sticker wear as the 3D view wants it: 0 new, 1 scraped away.
double sticker_scrape(const json::Value& value)
{
    const double wear = value.as_number(0.0);
    return wear >= 0.0 && wear <= 1.0 ? wear : 0.0;
}

}  // namespace

// Registers the commands for the Skin Database page.
void register_skin_database_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    ItemImageResolver& images = context.images;

    const auto skin_json = [&images](const json::Value& from, const CurrencyDefinition& currency) {
        InventoryItem art;
        art.itemName = from["displayName"].as_string();
        art.collectionName = from["collection"].as_string();
        art.itemType = InventoryItemType::Skin;
        const std::optional<RarityTier> rarity = rarity_of(from["rarity"].as_string(), art.itemName);
        art.rarity = rarity.value_or(RarityTier::Consumer);  // only names the picture
        images.remember(art);

        json::Value row = json::Value::object();
        row.set("dbItemId", from["itemId"].as_integer(0));
        row.set("name", art.itemName);
        row.set("artKey", ItemImageResolver::cache_key(art));
        row.set("picture", steam_picture(from["image"]));
        row.set("rarity", rarity ? to_string(*rarity) : std::string());
        row.set("collection", art.collectionName);
        row.set("isSkin", true);
        row.set("wear", from["wear"].is_string() ? from["wear"] : json::Value());
        row.set("floatValue", from["float"].is_number() ? from["float"] : json::Value());
        row.set("pattern", from["seed"].is_number() ? from["seed"] : json::Value());
        row.set("statTrak", from["statTrak"].as_bool(false));
        row.set("souvenir", from["souvenir"].as_bool(false));
        row.set("nameTag", from["nametag"].as_string());
        row.set("tournament", from["tournament"].as_string());
        row.set("source", from["origin"].as_string());
        row.set("sourceLabel", from["originLabel"].as_string());
        row.set("acquiredAt", from["acquiredAt"].as_integer(0));
        row.set("ownerSteamId", from["owner"]["steamId"].as_string());
        row.set("ownerName", from["owner"]["personaName"].as_string());

        // The website's price is in US dollars; it is the host's own, so it is the same number the
        // rest of the launcher shows once it is written in the player's currency.
        const bool priced = from["price"].is_number() && from["price"].as_number() > 0.0;
        const long long cents = priced ? std::llround(from["price"].as_number() * 100.0) : 0;
        row.set("priceCents", priced ? json::Value(cents) : json::Value());
        row.set("price", priced ? json::Value(format_currency_value(cents, currency)) : json::Value());

        json::Value stickers = json::Value::array();
        for (const json::Value& applied : from["stickers"].items()) {
            const std::string name = applied["name"].as_string();
            if (name.empty()) {
                continue;
            }
            InventoryItem stickerArt;
            stickerArt.itemName = name;
            stickerArt.collectionName = "Stickers";
            stickerArt.itemType = InventoryItemType::Sticker;
            images.remember(stickerArt);
            // The website names a sticker; the 3D view needs its number.
            const auto entry = catalog_by_exact_name().find(name);
            const bool known = entry != catalog_by_exact_name().end() && entry->second->collection == "Stickers";
            json::Value sticker = json::Value::object();
            sticker.set("slot", applied["slot"].as_integer(0));
            sticker.set("kit", known ? entry->second->defIndex : 0);
            sticker.set("name", name);
            sticker.set("artKey", ItemImageResolver::cache_key(stickerArt));
            sticker.set("picture", steam_picture(applied["image"]));
            sticker.set("wear", sticker_scrape(applied["wear"]));
            const bool stickerPriced = applied["price"].is_number() && applied["price"].as_number() > 0.0;
            sticker.set("price", stickerPriced ? json::Value(format_currency_value(
                                                     std::llround(applied["price"].as_number() * 100.0), currency))
                                               : json::Value());
            stickers.push_back(std::move(sticker));
        }
        row.set("stickers", std::move(stickers));
        return row;
    };

    /**
     * One page of the skin database. params are the website's own search names (search, sort, page,
     * perPage, minFloat, rarity, ...); the website checks each one and ignores what it does not know.
     * `problem` is empty when it worked, or why it did not: offline, busy, not_set_up, not_listed,
     * failed. A reason is an answer here, not an error, so the page can say it in the player's language.
     */
    dispatcher.register_command("skindb/list", Thread::Background,
        [&host, skin_json](const json::Value& params, Responder responder) {
            const SkinDatabaseReply reply = ask_skin_database(host, "skins", params);
            const CurrencyDefinition& currency = display_currency();
            json::Value skins = json::Value::array();
            for (const json::Value& item : reply.data["items"].items()) {
                skins.push_back(skin_json(item, currency));
            }
            json::Value result = json::Value::object();
            result.set("problem", reply.code);
            result.set("skins", std::move(skins));
            result.set("total", reply.data["total"].as_integer(0));
            result.set("pricesUnavailable", reply.data["pricesUnavailable"].as_bool(false));
            responder.ok(std::move(result));
        });

    /** The choices for the filters: collections, stickers, tournaments and where a skin came from. */
    dispatcher.register_command("skindb/choices", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const std::string list = params["list"].as_string();
            const bool names = list == "collections" || list == "stickers";
            const bool pairs = list == "tournaments" || list == "sources";
            if (!names && !pairs) {
                responder.fail("There is no such list.");
                return;
            }
            const SkinDatabaseReply reply = ask_skin_database(host, "skins/" + list, json::Value());
            json::Value choices = json::Value::array();
            for (const json::Value& entry : reply.data[list].items()) {
                json::Value choice = json::Value::object();
                if (names) {
                    choice.set("value", entry.as_string());
                    choice.set("label", entry.as_string());
                } else if (list == "tournaments") {
                    choice.set("value", std::to_string(entry["id"].as_integer(0)));
                    choice.set("label", entry["name"].as_string());
                } else {
                    choice.set("value", entry["value"].as_string());
                    choice.set("label", entry["label"].as_string());
                }
                choices.push_back(std::move(choice));
            }
            json::Value result = json::Value::object();
            result.set("problem", reply.code);
            result.set("choices", std::move(choices));
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
