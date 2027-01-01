#pragma once

// The 3D item preview: turns "this item" into a weapon model, its textures and
// the paint kit's parameters, extracted from the player's own game files into
// a cache folder the WebView reads over a virtual host.
//
// Nothing is shipped with the launcher and nothing is downloaded: every model
// and texture comes out of the game's pak01 VPKs (or a loose override), so the
// preview always shows the same files the game draws, including any the
// project has modded. The cache only saves re-extracting them.
//
// The UI's three.js viewer (ui/src/components/ItemPreview3D.tsx) composites
// the paint in a shader; this side only finds and converts the inputs and
// describes how to combine them. See docs/ITEM_PREVIEW_3D.md.

#include "csgo_project/json.hpp"
#include "csgo_project/models.hpp"
#include "csgo_project/source_assets.hpp"
#include "csgo_project/sticker_modeller.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace cs {

struct ItemPreviewSticker {
    int slot = 0;      // 0-based, as the item stores it
    int kit = 0;       // sticker kit id
    float wear = 0.0F; // scrape, 0 pristine .. 1
    // Where the player put it (csgo_gc's free sticker placement, 20 Oct
    // 2026). `set` false: the sticker sits on its slot's own spot.
    StickerPlacement placement;
};

struct ItemPreviewRequest {
    int defIndex = 0;
    int paintKit = 0;  // 0 = the vanilla weapon
    int paintSeed = 0;
    float wear = 0.0F;
    std::vector<ItemPreviewSticker> stickers;
    // StatTrak: the kill count the counter shows. -1 = not a StatTrak item.
    int statTrak = -1;
    // A sticker on its own (a sticker item, not one stuck on a weapon): the
    // sticker kit id. When set, defIndex and the paint fields are not used
    // and the preview is the sticker by itself, to turn over.
    int stickerKit = 0;

    // First person (the Loadout combo, 20 Oct 2026). Set by prepare_loadout,
    // not by the bridge's items/preview.
    //
    // `viewmodelSequences`: show the weapon's first-person model (knives
    // too, not their world model) posed in the first of these sequences it
    // has, by activity or label -- the idle the player sees it held in.
    std::vector<std::string> viewmodelSequences;
    // `armsOnto`: gloves only. The first-person arms (model_player, not the
    // icon model), bone-merged onto these bones of a posed weapon, in its
    // space. `armsOntoKey` names that weapon and pose for the mesh cache.
    const std::vector<source::Attachment>* armsOnto = nullptr;
    std::string armsOntoKey;
    // Receives the bones of the model as posed, when set (the weapon's,
    // for the arms to be merged onto).
    std::vector<source::Attachment>* bonesOut = nullptr;
};

class ItemPreviewService {
public:
    // Host name the cache folder is mapped to in the WebView. Kept separate
    // from csgoproject.assets so the install folder never has to be
    // writable and a cleared cache cannot take the UI with it.
    static constexpr const wchar_t* kVirtualHostW = L"csgoproject.preview";
    static constexpr const char* kVirtualHost = "csgoproject.preview";

    // Bump when the cached file formats change, so an old cache is ignored
    // rather than misread. v2: the clamp sidecars arrived; a v1 cache has no
    // way to say that a sheet must not repeat.
    static constexpr const char* kCacheVersion = "v2";

    // %LOCALAPPDATA%\CSGO Project\item_preview. Created on demand.
    static std::filesystem::path cache_directory();

    void set_logger(std::function<void(const std::string&)> logger);

    /**
     * `gameExecutable` is the configured CSGO Project.exe; the content
     * folder (the one with pak01_dir.vpk) is found next to it. `itemsGame` is
     * the schema to read, normally assets/gc/items_game.txt; when it cannot be
     * read the game's own scripts/items/items_game.txt is used. Cheap to call
     * repeatedly: it only reopens when a path changed. Never waits for a
     * preview that is being prepared (it is called on the UI thread).
     */
    void configure(const std::filesystem::path& gameExecutable, const std::filesystem::path& itemsGame);

    void configure_pack(const std::filesystem::path& packRoot, const std::filesystem::path& itemsGame,
                        const std::filesystem::path& cacheRoot, const std::string& urlBase);
    /** The cache folder in use when configure_pack set one, else cache_directory(). */
    std::filesystem::path active_cache_root() const;
    /**
     * Where converted files go instead of cache_directory(), for the pack
     * builder (its own scratch folder, so the player's launcher cache is not
     * filled with every skin). Empty: the normal folder.
     */
    void set_cache_root(const std::filesystem::path& cacheRoot);
    /** Passed to the game file reader: see GameFiles::set_recorder. */
    void set_file_recorder(std::function<void(const std::string&)> recorder);
    /**
     * The host's cache limit (24 Dec 2026, preview_cache_limit.hpp). Set
     * before the first prepare. `mayWrite` is asked before a texture, side
     * file or mesh is written; false: nothing is written and the preview
     * fails with a note. `written` is told every file written, `found` every
     * one found already made, so the limit counts it as used and never removes
     * a file the answer being made names. Not set (the launcher): as before.
     */
    void set_write_hooks(std::function<bool()> mayWrite, std::function<void(const std::filesystem::path&)> written,
                         std::function<void(const std::filesystem::path&)> found);

    /**
     * Extracts whatever this item needs into the cache and fills `out` with
     * the viewer's description (see ItemPreview in ui/src/bridge/types.ts).
     * Thread-safe; serialised internally because extraction is disk-bound and
     * two previews of the same weapon would only race to write one file.
     */
    bool prepare(const ItemPreviewRequest& request, json::Value& out, std::string& error);

    /**
     * The Loadout combo (20 Oct 2026): a weapon as its owner sees it in
     * first person -- the viewmodel in its idle pose -- with the side's
     * gloves bone-merged onto it, as the game attaches the arms. `out` is
     * { weapon: ItemPreview, arms: ItemPreview | null, debug: {...} }, both
     * meshes in the weapon's model space. `gloves.defIndex` 0 means no
     * gloves (the weapon alone). A glove that cannot be merged is not an
     * error: arms comes back null and debug says why.
     */
    bool prepare_loadout(const ItemPreviewRequest& weapon, const ItemPreviewRequest& gloves, json::Value& out,
                         std::string& error);

    /**
     * The sticker studio (22 Oct 2026): the model the game will make for a
     * sticker on weapon `defIndex` in `slot`, placed at `placement` (in the
     * slot's own frame, as the item keeps it), made by the game's own code
     * (sticker_modeller.hpp). `out` is { slot, built, offGun, why, url,
     * vertexCount, indexCount, ao }: `url` the mesh as for any sticker, null
     * when there is none; `offGun` when the game would show nothing there.
     * `paintKit`: the item's finish, so a CS2 port's sticker is made on the
     * gun model the item is drawn with (see model_def).
     */
    bool sticker_model(int defIndex, int slot, const StickerPlacement& placement, json::Value& out, std::string& error,
                       int paintKit = 0);

    // Exposed for tests.
    struct PaintKit {
        int id = 0;
        std::string name;
        int style = 0;
        std::string pattern;
        std::string normal;
        bool useNormal = false;
        int colors[4][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
        float patternScale = 0.5F;
        float offsetXStart = 0.0F, offsetXEnd = 0.0F;
        float offsetYStart = 0.0F, offsetYEnd = 0.0F;
        float rotateStart = 0.0F, rotateEnd = 0.0F;
        float wearRemapMin = 0.06F, wearRemapMax = 0.8F;
        float wearDefault = 0.1F;
        float phongExponent = 16.0F;
        float phongIntensity = 255.0F;
        float phongAlbedoBoost = -1.0F;
        bool ignoreWeaponSizeScale = false;
        bool onlyFirstMaterial = false;
        float pearlescent = 0.0F;
        // CS2 ports (6 Nov 2026). "cs2_composite_name": the kit's own
        // composite inputs, customization/<folder>/<this>_masks / _ao /
        // _surface / _pos.vtf in place of the gun's <Name>_*, the way csgo_gc
        // hands the game's compositor a copy of the paintable material with
        // this Name (csgo_gc cs2_items.cpp, CompositeMaterialFor).
        std::string compositeName;
        // "cs2_seed_variant" "<parent> <draw> <min> <max> <lo> <hi>": this
        // kit is one colour step of kit <parent> (CS2's Heat Treated), drawn
        // for the seeds whose stream's draw <draw> (0-based), a
        // RandomFloat(min, max), falls in [lo, hi). Never on an item.
        int variantOf = 0;
        int variantDraw = 0;
        float variantMin = 0.0F, variantMax = 1.0F;
        float variantLo = 0.0F, variantHi = 1.0F;
        // Glove kits: the CustomCharacter composite VMT and the keys the kit
        // overrides on the glove's own material.
        std::string vmtPath;
        std::vector<std::pair<std::string, std::string>> vmtOverrides;
    };
    struct PaintableMaterial {
        std::string name;        // customization texture prefix ("knife_karam")
        std::string material;    // MDL material it paints: OrigMat, else Name ("karam")
        std::string folder;      // customization folder: FolderName, else Name
        float uvScale = 1.0F;
        float weaponLength = 0.0F;
        int viewmodelDim = 2048;
        bool baseTextureOverride = false;
        bool mirrorPattern = false;  // gloves: the right hand mirrors the pattern
    };
    struct Weapon {
        int defIndex = 0;
        std::string name;        // weapon_ak47
        std::string modelPlayer; // models/weapons/v_rif_ak47.mdl
        std::string modelWorld;
        std::vector<PaintableMaterial> paintable;
        // The prefab's stickers block, by slot: the first-person decal model
        // the game bone-merges onto the viewmodel for that slot.
        std::vector<std::string> stickerGeometry;
        // ... and the slot's base material (viewmodel_material): the decal's
        // own AO sheet and wear remap, which the sticker's material merges over.
        std::vector<std::string> stickerMaterial;
        // Gloves: paint_data names whole VMTs, the kit is a CustomCharacter
        // VMT, and the game poses the hands with "icon display model".
        bool gloves = false;
        std::string iconModel;
        bool hasCamera = false;
        float cameraAngles[3] = {0, 0, 0};
        float cameraOffset[3] = {0, 0, 0};
        float cameraFov = 0.0F;  // camera_fov, 0 when the schema does not say
        // The lights the game's icon renderer sets up for this weapon
        // (inventory_image_data: spot_light_key / spot_light_rim /
        // point_light_accent, merged down the prefab chain the way the
        // schema's own inheritance works). Positions and look-at points are
        // in the model's own space, colours are Source light values (1 lights
        // a white surface facing it to white, and they run well above 1).
        struct IconLight {
            std::string name;  // "key", "rim", "accent"
            bool spot = false;
            float position[3] = {0, 0, 0};
            float lookAt[3] = {0, 0, 0};
            float color[3] = {1, 1, 1};
            float innerCone = 0.0F;
            float outerCone = 0.0F;
        };
        std::vector<IconLight> iconLights;
        bool iconOverrideDefaultLight = false;
        // The "stattrak model" attribute: the counter the game bone-merges
        // onto the weapon's "v_weapon.stattrack" bone (models/weapons/
        // stattrack.mdl on guns, stattrack_cut.mdl on knives).
        std::string statTrakModel;
    };

    // The pattern placement a seed picks, as the game rolls it.
    // Everything the game rolls from the seed, in the order it rolls it
    // (cs_custom_weapon_visualsdata_processor.cpp): pattern offset X, Y and
    // rotation from the kit's ranges, then the scratch sheet's scale (1.6-1.8),
    // offset and rotation, then the same three for the grime sheet.
    struct Placement {
        float offsetX = 0.0F;
        float offsetY = 0.0F;
        float rotation = 0.0F;
        float wearScale = 1.7F;
        float wearOffsetX = 0.0F;
        float wearOffsetY = 0.0F;
        float wearRotation = 0.0F;
        float grungeScale = 1.7F;
        float grungeOffsetX = 0.0F;
        float grungeOffsetY = 0.0F;
        float grungeRotation = 0.0F;
    };
    static Placement roll_placement(const PaintKit& kit, int seed);

    // Parses items_game text into the tables below (replacing them).
    bool load_schema_text(const std::string& text, std::string& error);
    const Weapon* weapon(int defIndex) const;
    const PaintKit* paint_kit(int id) const;
    /**
     * The weapon definition whose model an item of def `defIndex` with paint
     * kit `paintKit` is drawn with. A CS2 port is stored as the stock gun
     * plus its CS2 kit (def 7 + 1449, AK-47 | AUTOEXEC: the catalog, the
     * host, inventory.txt), but its finish is painted on CS2's mesh and UVs,
     * which the schema carries as an item of its own, def 9000 + N
     * (weapon_ak47_cs2, v_rif_ak47_cs2.mdl). The schema's inventory icons say
     * which kits go on that mesh: a port's icon is keyed on the stock gun
     * (alternate_icons2 > weapon_icons, def << 16 | kit << 2 | wear) but
     * named after the CS2-mesh item it is rendered from
     * (econ/default_generated/weapon_ak47_cs2_ak47_autoexec_camo_light), so
     * such a kit is drawn on 9000 + N. Everything else: `defIndex` itself.
     */
    int model_def(int defIndex, int paintKit) const;
    /**
     * The kit a seed is drawn with: `kit` itself, or the colour step its
     * seed rolls when the schema gives it "cs2_seed_variant" kits (CS2's Heat
     * Treated, whose colour CS2 rolls per seed; csgo_gc does the same swap
     * for the game, cs2_items.cpp SeedVariantFor).
     */
    const PaintKit* seed_variant(const PaintKit& kit, int seed) const;

private:
    bool ensure_open(std::string& error);
    void log(const std::string& line) const;

    // `frame` picks one frame of an animated sheet (the StatTrak digits).
    std::string extract_texture(const std::string& vtfPath, std::vector<std::string>& notes, int frame = 0);
    // The same for a VTF that is not in the game's files but already in
    // hand (one out of a csgo_gc sticker pack); `name` is what the cache
    // file is named after.
    std::string extract_texture_bytes(const std::string& name, const source::Bytes& vtf, std::vector<std::string>& notes);
    std::string convert_texture(const std::filesystem::path& target, const source::Bytes& vtf, const std::string& name,
                                std::vector<std::string>& notes, int frame);
    // The flat shading sheet a placed sticker gets when the game has not
    // baked one for it (csgo_gc's ao_flat values). Written once.
    std::string flat_sticker_ao(std::vector<std::string>& notes);
    // A sticker the player moved off its slot's spot (free sticker placement,
    // 20 Oct 2026). Fills the entry's geometry -- the game's own generated
    // model for that spot when csgo_gc has made one, else a frame for the
    // viewer to project the art with -- and the shading sheet to use. False
    // when the sticker cannot be shown placed at all.
    // First person (the Loadout combo), `gun` and `stockDecal` are still in
    // the bind pose, and `mergeOnto` / `posedStockDecal` / `poseKey` carry
    // the result onto the posed weapon: the game's generated model is
    // bone-merged like any decal, a hand-placed frame moved by its bone.
    bool made_sticker_json(const Weapon& w, int slot, const StickerPlacement& placement, json::Value& entry,
                           std::string& aoUrl, const std::vector<source::Attachment>* mergeOnto, const std::string& poseKey,
                           bool& offGun, std::string& why, std::vector<std::string>& notes);
    bool placed_sticker_json(const Weapon& w, const ItemPreviewSticker& sticker, const source::StudioModel& gun,
                             const source::StudioModel* stockDecal, json::Value& entry, std::string& aoUrl,
                             std::vector<std::string>& notes,
                             const std::vector<source::Attachment>* mergeOnto = nullptr,
                             const source::StudioModel* posedStockDecal = nullptr, const std::string& poseKey = std::string());
    // What the weapon's own VMT says about the material.
    struct MaterialInfo {
        std::string baseTexture;
        std::string bumpmap;
        std::string exponentTexture;
        float phongExponent = 4.0F;   // $phongexponent, when there is no sheet
        float phongBoost = 1.0F;
        float phongAlbedoBoost = -1.0F;  // $phongalbedoboost; -1 = not in the VMT
        bool phongAlbedoTint = false;    // $phongalbedotint
        bool hidden = false;             // $alpha 0 / $no_draw: not drawn at all
        bool found = false;
    };
    MaterialInfo read_material(const std::string& material, const std::vector<std::string>& dirs);
    // Gloves: one entry per model material, carrying the CustomCharacter
    // composite's inputs (see docs/ITEM_PREVIEW_3D.md).
    void prepare_glove_materials(const Weapon& w, const PaintKit* kit, const ItemPreviewRequest& request,
                                 const source::StudioModel& model, json::Value& materials,
                                 std::vector<std::string>& notes);
    // The combo's animations (draw, idle, inspect): the weapon's skeleton
    // played out, and each model's skin plus a skinning matrix per bone per
    // frame, added to its preview JSON as "skin". Held under mutex_.
    void animate_loadout(json::Value& weaponJson, json::Value& armsJson, json::Value& debug);
    std::string find_pattern(const std::string& pattern, int style) const;
    // customization/<folder>/<name>_<suffix>.vtf, as the game's compositor
    // names it; when there is no such file (or no name), the first sheet in
    // the folder with that suffix.
    std::string find_customization(const std::string& folder, const std::string& suffix,
                                   const std::string& name = std::string()) const;
    std::string find_shared(const std::string& token) const;
    std::string url_for(const std::filesystem::path& file) const;

    // Held for a whole prepare(): everything below except the three members
    // configMutex_ guards.
    mutable std::mutex mutex_;
    // Guards only logger_ and the two configured paths, and is never held
    // across any work, so configure() on the UI thread cannot stall behind an
    // extraction in progress. Taken after mutex_ when both are needed.
    mutable std::mutex configMutex_;
    std::function<void(const std::string&)> logger_;

    std::filesystem::path gameExecutable_;
    std::filesystem::path itemsGame_;
    // configure_pack / set_cache_root (guarded by configMutex_).
    std::filesystem::path packRoot_;
    std::filesystem::path cacheOverride_;
    std::string urlBase_;
    std::string openedUrlBase_;
    std::filesystem::path openedExecutable_;
    std::filesystem::path openedItemsGame_;
    bool opened_ = false;
    std::string openError_;

    source::GameFiles files_;
    std::vector<std::string> customizationFiles_;  // every vtf under .../customization/
    std::map<int, Weapon> weapons_;
    std::map<int, PaintKit> paintKits_;
    PaintKit defaultKit_;  // kit 0, the schema's defaults for every other kit
    // (stock def N, kit) -> 9000 + N, for the kits the icons put on the CS2 mesh only (model_def).
    std::map<std::pair<int, int>, int> cs2MeshDefs_;
    // parent kit -> its "cs2_seed_variant" kits, in schema order (seed_variant).
    std::map<int, std::vector<int>> seedVariants_;
    std::map<int, std::string> stickerMaterials_;  // sticker kit id -> sticker_material
    // Placed stickers' models made here this session, by gun, slot and placement.
    std::map<std::string, StickerModel> madeStickers_;
    // One sticker's material, the way econ_item_view.cpp builds it: `base`
    // (a weapon slot's own decal material, or empty for a sticker on its own)
    // with the sticker kit's material merged over it. Fills `entry` with the
    // art and every WeaponDecal parameter the viewer reads. False (with a
    // note) when the kit or its artwork cannot be found.
    bool sticker_material_json(int kit, source::KvNode base, json::Value& entry, std::vector<std::string>& notes);
    // A sticker item on its own: no weapon, just the sticker, which the
    // viewer draws on a flat card cut to the art's shape.
    bool prepare_loose_sticker(const ItemPreviewRequest& request, json::Value& out, std::string& error);
    bool write_mesh(const source::StudioModel& model, const std::string& modelBase, std::filesystem::path& file,
                    std::string& error);
    // The StatTrak counter, placed on the weapon's "v_weapon.stattrack" bone
    // the way the game bone-merges it, with its digits set to the kill count.
    // Null when the item is not StatTrak or the weapon has no place for one.
    json::Value prepare_stat_trak(const Weapon& w, const ItemPreviewRequest& request, const source::StudioModel& model,
                                  const std::string& modelBase, float scale, std::vector<std::string>& notes);
    std::filesystem::path cacheRoot_;
    // The host's cache limit hooks (set_write_hooks); empty in the launcher.
    std::function<bool()> mayWrite_;
    std::function<void(const std::filesystem::path&)> written_;
    bool may_write_cache() const { return !mayWrite_ || mayWrite_(); }
    void wrote_cache(const std::filesystem::path& file) const
    {
        if (written_) written_(file);
    }
    std::function<void(const std::filesystem::path&)> found_;
    void found_cache(const std::filesystem::path& file) const
    {
        if (found_) found_(file);
    }
    // Cache URLs of sheets flagged CLAMPS / CLAMPT, filled while preparing.
    std::map<std::string, std::pair<bool, bool>> clamp_;
    // Cache URLs of volume sheets, with their slice count, filled while preparing.
    std::map<std::string, int> volume_;
};

}  // namespace cs
