// ---------------------------------------------------------------------------
// The 3D item preview, item pictures and item history: "items/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

namespace {

// The 3D preview's one extraction service, shared by items/preview and
// items/preview-loadout so they share its cache lock and its logger.
ItemPreviewService& shared_item_preview_service()
{
    static ItemPreviewService service;
    static std::once_flag loggerOnce;
    std::call_once(loggerOnce, [] {
        service.set_logger([](const std::string& line) { log_info("preview", line); });
    });
    return service;
}

}  // namespace

// Registers the commands for the 3D view of an item.
void register_item_preview_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    ItemImageResolver& images = context.images;

    /**
     * The 3D preview (ItemPreview3D.tsx): a weapon model, its textures and the
     * paint kit's parameters, pulled out of the player's own game files into
     * %LOCALAPPDATA%\CSGO Project\item_preview and served from the
     * csgoproject.preview virtual host. See docs/ITEM_PREVIEW_3D.md.
     *
     * Caller, because it reads the inventory (UI-thread state) to turn an item
     * id into def index / paint kit / seed / wear; the extraction itself, which
     * can take a second for a 4 MB texture the first time, runs on its own
     * thread and answers from there. Items not in the inventory (a trade
     * partner's, a shop row) are asked for by name, with float and pattern.
     */
    dispatcher.register_command("items/preview", Thread::Caller,
        [&host](const json::Value& params, Responder responder) {
            // One service for this and items/preview-loadout, so the two
            // never extract into the same cache at once.
            ItemPreviewService& service = shared_item_preview_service();

            ItemPreviewRequest request;
            std::string itemName;
            const long long itemId = params["itemId"].as_integer(0);
            if (itemId > 0) {
                bool found = false;
                for (const InventoryItem& item : host.state().active_inventory_snapshot()) {
                    if (item.itemId == itemId) {
                        itemName = item.itemName;
                        request.paintKit = item.paintKit;
                        request.paintSeed = item.paintSeed > 0 ? item.paintSeed : (item.itemId % 1000) + 1;
                        request.wear = item.floatValue;
                        // StatTrak: the counter on the model shows this count.
                        request.statTrak = item.statTrakCount;
                        // Slot i holds stickerKits[i]; 0 is an empty slot.
                        for (std::size_t slot = 0; slot < item.stickerKits.size(); ++slot) {
                            if (item.stickerKits[slot] <= 0) {
                                continue;
                            }
                            ItemPreviewSticker sticker;
                            sticker.slot = static_cast<int>(slot);
                            sticker.kit = item.stickerKits[slot];
                            sticker.wear = slot < item.stickerWears.size() ? item.stickerWears[slot] : 0.0F;
                            // Where it was placed (free sticker placement, 20 Oct 2026).
                            if (slot < item.stickerPlacements.size()) {
                                sticker.placement = item.stickerPlacements[slot];
                            }
                            request.stickers.push_back(sticker);
                        }
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    responder.fail("That item is no longer in your inventory.");
                    return;
                }
            } else {
                itemName = trim_copy(params["name"].as_string());
                request.wear = static_cast<float>(params["floatValue"].as_number(0.0));
                request.paintSeed = static_cast<int>(params["pattern"].as_integer(0));
                // StatTrak items carry their kill count; without one the
                // counter reads zero.
                if (params["statTrak"].as_bool(false)) {
                    request.statTrak = static_cast<int>(std::clamp<long long>(params["statTrakKills"].as_integer(0), 0, 999999));
                }
                for (const json::Value& entry : params["stickers"].items()) {
                    ItemPreviewSticker sticker;
                    sticker.slot = static_cast<int>(entry["slot"].as_integer(-1));
                    sticker.kit = static_cast<int>(entry["kit"].as_integer(0));
                    sticker.wear = static_cast<float>(entry["wear"].as_number(0.0));
                    // Its placement, when the row carried one (the shape
                    // stickers_json sends: across / up / rotate / size).
                    const json::Value& where = entry["placement"];
                    if (where.is_object()) {
                        char text[128];
                        std::snprintf(text, sizeof(text), "%.4f:%.4f:%.4f:%.4f", where["across"].as_number(0.0),
                                      where["up"].as_number(0.0), where["rotate"].as_number(0.0), where["size"].as_number(1.0));
                        parse_sticker_placement_values(text, sticker.placement);
                    }
                    if (sticker.slot >= 0 && sticker.kit > 0) {
                        request.stickers.push_back(sticker);
                    }
                }
            }
            const auto entryIt = catalog_by_exact_name().find(itemName);
            if (itemName.empty() || entryIt == catalog_by_exact_name().end() || entryIt->second->defIndex <= 0) {
                responder.fail("This item has no 3D model.");
                return;
            }
            if (entryIt->second->collection == "Stickers") {
                // A sticker item (12 Oct 2026): the catalog's defIndex holds
                // its sticker kit id, not a weapon. The preview is the sticker
                // on its own, unscraped, with nothing stuck on it.
                request = ItemPreviewRequest{};
                request.stickerKit = entryIt->second->defIndex;
            } else {
                request.defIndex = entryIt->second->defIndex;
                if (request.paintKit <= 0) {
                    request.paintKit = entryIt->second->paintKitId;
                }
            }
            if (request.paintSeed <= 0) {
                request.paintSeed = 1;
            }

            const GameLaunchSettings settings = GameLaunchSettings::load();
            std::filesystem::path itemsGame = module_directory() / "assets" / "gc" / "items_game.txt";
            std::error_code ec;
            if (!std::filesystem::is_regular_file(itemsGame, ec)) {
                itemsGame = module_directory().parent_path() / "assets" / "gc" / "items_game.txt";
            }
            service.configure(std::filesystem::path(utf8_to_wide(settings.executablePath)), itemsGame);

            std::thread([request, itemName, responder]() {
                json::Value result;
                std::string error;
                bool ok = false;
                try {
                    ok = shared_item_preview_service().prepare(request, result, error);
                } catch (const std::exception& exception) {
                    error = std::string("The preview failed: ") + exception.what();
                } catch (...) {
                    error = "The preview failed.";
                }
                if (!ok) {
                    responder.fail(error.empty() ? "The preview could not be prepared." : error);
                    return;
                }
                result.set("itemName", itemName);
                responder.ok(std::move(result));
            }).detach();
        });

    /**
     * The sticker studio (22 Oct 2026): the model the game will make for one
     * sticker being placed on the player's gun, made by the game's own code
     * (ItemPreviewService::sticker_model), so the studio shows what the game
     * will show -- or that the game would show nothing there. Returns
     * { slot, built, offGun, why, url, vertexCount, indexCount, ao }.
     *
     * params: { itemId: the gun's local inventory id, slot: 0-9,
     *           placement: { across, up, rotate, size } in the slot's own frame }
     */
    dispatcher.register_command("items/sticker-model", Thread::Caller,
        [&host](const json::Value& params, Responder responder) {
            const long long itemId = params["itemId"].as_integer(0);
            const int slot = static_cast<int>(params["slot"].as_integer(-1));
            std::string itemName;
            int paintKit = 0;  // a CS2 port's sticker goes on the CS2 mesh (ItemPreviewService::model_def)
            for (const InventoryItem& item : host.state().active_inventory_snapshot()) {
                if (item.itemId == itemId) {
                    itemName = item.itemName;
                    paintKit = item.paintKit;
                    break;
                }
            }
            if (itemName.empty()) {
                responder.fail("That item is no longer in your inventory.");
                return;
            }
            const auto entryIt = catalog_by_exact_name().find(itemName);
            if (entryIt == catalog_by_exact_name().end() || entryIt->second->defIndex <= 0 ||
                entryIt->second->collection == "Stickers") {
                responder.fail("This item takes no stickers.");
                return;
            }
            if (slot < 0 || slot >= kGcStickerSlots) {
                responder.fail("There is no such sticker slot.");
                return;
            }
            // As items/preview reads a placement: through the text the item
            // keeps it as, so the ranges are the same.
            StickerPlacement placement;
            const json::Value& where = params["placement"];
            char text[128];
            std::snprintf(text, sizeof(text), "%.4f:%.4f:%.4f:%.4f", where["across"].as_number(0.0),
                          where["up"].as_number(0.0), where["rotate"].as_number(0.0), where["size"].as_number(1.0));
            parse_sticker_placement_values(text, placement);
            const int defIndex = entryIt->second->defIndex;

            ItemPreviewService& service = shared_item_preview_service();
            const GameLaunchSettings settings = GameLaunchSettings::load();
            std::filesystem::path itemsGame = module_directory() / "assets" / "gc" / "items_game.txt";
            std::error_code ec;
            if (!std::filesystem::is_regular_file(itemsGame, ec)) {
                itemsGame = module_directory().parent_path() / "assets" / "gc" / "items_game.txt";
            }
            service.configure(std::filesystem::path(utf8_to_wide(settings.executablePath)), itemsGame);

            if (paintKit <= 0) {
                paintKit = entryIt->second->paintKitId;
            }

            std::thread([defIndex, paintKit, slot, placement, responder]() {
                json::Value result;
                std::string error;
                bool ok = false;
                try {
                    ok = shared_item_preview_service().sticker_model(defIndex, slot, placement, result, error, paintKit);
                } catch (const std::exception& exception) {
                    error = std::string("The sticker's model failed: ") + exception.what();
                } catch (...) {
                    error = "The sticker's model failed.";
                }
                if (!ok) {
                    responder.fail(error.empty() ? "The sticker's model could not be made." : error);
                    return;
                }
                responder.ok(std::move(result));
            }).detach();
        });

    /**
     * The Loadout combo (20 Oct 2026): a weapon from the inventory held in
     * first person, in the gloves equipped for that side -- or the side's
     * default gloves (items_game 5028 T, 5029 CT) when none are. Returns
     * { weapon: ItemPreview, arms: ItemPreview | null, debug }, both meshes
     * in the weapon's model space (ItemPreviewService::prepare_loadout).
     *
     * params: { weaponItemId, gloveItemId?: 0 = the side's default, team: 'T' | 'CT' }
     */
    dispatcher.register_command("items/preview-loadout", Thread::Caller,
        [&host](const json::Value& params, Responder responder) {
            ItemPreviewService& service = shared_item_preview_service();
            const std::vector<InventoryItem> inventory = host.state().active_inventory_snapshot();
            const auto request_for = [&inventory](long long itemId, ItemPreviewRequest& request, std::string& name) {
                for (const InventoryItem& item : inventory) {
                    if (item.itemId != itemId) {
                        continue;
                    }
                    name = item.itemName;
                    request.paintKit = item.paintKit;
                    request.paintSeed = item.paintSeed > 0 ? item.paintSeed : (item.itemId % 1000) + 1;
                    request.wear = item.floatValue;
                    request.statTrak = item.statTrakCount;
                    for (std::size_t slot = 0; slot < item.stickerKits.size(); ++slot) {
                        if (item.stickerKits[slot] <= 0) {
                            continue;
                        }
                        ItemPreviewSticker sticker;
                        sticker.slot = static_cast<int>(slot);
                        sticker.kit = item.stickerKits[slot];
                        sticker.wear = slot < item.stickerWears.size() ? item.stickerWears[slot] : 0.0F;
                        // Where the player moved it, as items/preview passes it.
                        if (slot < item.stickerPlacements.size()) {
                            sticker.placement = item.stickerPlacements[slot];
                        }
                        request.stickers.push_back(sticker);
                    }
                    const auto entryIt = catalog_by_exact_name().find(name);
                    if (entryIt == catalog_by_exact_name().end() || entryIt->second->defIndex <= 0 ||
                        entryIt->second->collection == "Stickers") {
                        return false;
                    }
                    request.defIndex = entryIt->second->defIndex;
                    if (request.paintKit <= 0) {
                        request.paintKit = entryIt->second->paintKitId;
                    }
                    if (request.paintSeed <= 0) {
                        request.paintSeed = 1;
                    }
                    return true;
                }
                return false;
            };

            ItemPreviewRequest weaponRequest;
            std::string weaponName;
            if (!request_for(params["weaponItemId"].as_integer(0), weaponRequest, weaponName)) {
                responder.fail("That item is no longer in your inventory, or has no 3D model.");
                return;
            }
            ItemPreviewRequest gloveRequest;
            std::string gloveName;
            const long long gloveItemId = params["gloveItemId"].as_integer(0);
            if (gloveItemId > 0) {
                if (!request_for(gloveItemId, gloveRequest, gloveName)) {
                    responder.fail("Those gloves are no longer in your inventory.");
                    return;
                }
            } else {
                // The side's own gloves: what every player wears with nothing equipped.
                gloveRequest.defIndex = params["team"].as_string() == "T" ? 5028 : 5029;
                gloveRequest.paintSeed = 1;
            }

            const GameLaunchSettings settings = GameLaunchSettings::load();
            std::filesystem::path itemsGame = module_directory() / "assets" / "gc" / "items_game.txt";
            std::error_code ec;
            if (!std::filesystem::is_regular_file(itemsGame, ec)) {
                itemsGame = module_directory().parent_path() / "assets" / "gc" / "items_game.txt";
            }
            service.configure(std::filesystem::path(utf8_to_wide(settings.executablePath)), itemsGame);

            std::thread([weaponRequest, gloveRequest, weaponName, gloveName, responder]() {
                json::Value result;
                std::string error;
                bool ok = false;
                try {
                    ok = shared_item_preview_service().prepare_loadout(weaponRequest, gloveRequest, result, error);
                } catch (const std::exception& exception) {
                    error = std::string("The preview failed: ") + exception.what();
                } catch (...) {
                    error = "The preview failed.";
                }
                if (!ok) {
                    responder.fail(error.empty() ? "The preview could not be prepared." : error);
                    return;
                }
                result.set("weaponName", weaponName);
                result.set("glovesName", gloveName);
                responder.ok(std::move(result));
            }).detach();
        });

    dispatcher.register_command("items/images", Thread::Background,
        [&images](const json::Value& params, Responder responder) {
            // Bounded: a page asking for a thousand would hold this worker for
            // as long as it took, and no grid shows a thousand at once.
            constexpr std::size_t kMaxPerRequest = 120;
            json::Value found = json::Value::object();
            std::size_t resolved = 0;
            for (const json::Value& key : params["keys"].items()) {
                if (resolved >= kMaxPerRequest) {
                    break;
                }
                const std::string& artKey = key.as_string();
                if (artKey.empty()) {
                    continue;
                }
                ++resolved;
                // An item with no artwork is reported as an EMPTY string rather
                // than omitted, so the page stops asking. Omitting it would be
                // indistinguishable from "not resolved yet".
                found.set(artKey, images.url_for_key(artKey));
            }
            json::Value result = json::Value::object();
            result.set("images", std::move(found));
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
