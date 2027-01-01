/**
 * The 3D item preview and item history.
 *
 * Split out of ../types.ts on 19 Dec 2026. Pages import from ../types, which passes
 * everything here on.
 */

import type { StickerPlacement } from './stickers';

/**
 * One item, ready for the 3D viewer. URLs point at the launcher's preview
 * cache (https://csgoproject.preview/...), which only ever holds files the
 * launcher extracted from the game's VPKs.
 */
/** A player as the ownership strip names them: by Steam id, with the name shown everywhere else. */
export interface ItemHistoryPlayer {
  /** Empty when the host has no player for this hand (an item created by the host itself). */
  steamId: string;
  name: string;
}

/**
 * One change of hands, from ownership_history: who received the item, from
 * whom (empty when it was created then: unboxed, dropped, traded up for,
 * spawned), when, and why. `reason` is the host's provenance vocabulary --
 * trade, market_sale, case_opening, trade_up, drop, purchased, admin_spawn,
 * season_reward, referral_reward, base_item, migration, launcher, restore --
 * and new words may appear; show the ones you know and say "changed hands"
 * for the rest.
 */
export interface ItemHistoryRow {
  historyId: number;
  to: ItemHistoryPlayer;
  fromSteamId: string;
  at: number;
  reason: string;
}

export interface ItemHistory {
  /** The holder of record right now (the last hand, even if the item was since deleted). */
  owner: ItemHistoryPlayer;
  deleted: boolean;
  /** Newest first. May be empty for an item older than the history log. */
  history: ItemHistoryRow[];
}

export interface ItemPreview {
  itemName: string;
  /** Schema name of the weapon, e.g. "weapon_ak47" ("sticker" for a sticker on its own). */
  weapon: string;
  /**
   * True for a sticker item on its own (12 Oct 2026): `model` is null and
   * `stickers` holds the one sticker, with no decal model (`url` null). The
   * viewer draws it on a flat card cut to the art's outline.
   */
  sticker?: boolean;
  /** Null for a sticker on its own (see `sticker`). */
  model: {
    /**
     * Float32 interleaved [px py pz nx ny nz u v] x vertexCount, then Uint32
     * indices x indexCount. Source units, Z up, counter-clockwise triangles.
     */
    url: string;
    path: string;
    vertexCount: number;
    indexCount: number;
    parts: { material: number; first: number; count: number }[];
    boundsMin: [number, number, number];
    boundsMax: [number, number, number];
    /** True when the mesh is in the first frame of its first sequence (gloves) rather than the bind pose. */
    posed?: boolean;
    /**
     * First person only (items/preview-loadout): the sequence the pose came
     * from, every sequence the model has, how many of its bones were merged
     * onto the weapon's, and anything that went wrong. For the debug view.
     */
    pose?: {
      sequence: string;
      sequences: string[];
      mergedBones: number;
      boneCount: number;
      note: string;
      bones: string[];
    };
    /**
     * The model's own icon camera ("camera_inventory" attachment), in model
     * space: where the game shoots the inventory icon from, which way it
     * looks and which way is up. The viewer starts there.
     */
    inventoryCamera?: {
      position: [number, number, number];
      forward: [number, number, number];
      up: [number, number, number];
    };
  } | null;
  materials: ItemPreviewMaterial[];
  /** null for a vanilla weapon or knife. */
  paint: ItemPreviewPaint | null;
  /**
   * Applied stickers, each as the game's own first-person decal model for its
   * slot (same file format and coordinate space as `model`) plus the art.
   */
  stickers: ItemPreviewSticker[];
  /**
   * The StatTrak counter, for a StatTrak item: the game's own counter model,
   * already placed on the weapon (same coordinate space as `model`), with its
   * digit meshes set to the kill count. Null or absent otherwise.
   */
  statTrak?: ItemPreviewStatTrak | null;
  /**
   * items/preview-loadout only: what the viewer needs to animate the mesh
   * itself -- the bind pose and weights, and a skinning matrix per bone per
   * frame for the draw, the idle and the inspect. Absent when the
   * animations could not be read; the posed mesh still shows.
   */
  skin?: ItemPreviewSkin;
  /** items_game's inventory_image_data, when the weapon has one. */
  camera: { angles: [number, number, number]; offset: [number, number, number]; fov?: number } | null;
  /**
   * The lights the game's icon renderer uses for this weapon (items_game's
   * inventory_image_data: the key spot, the rim spot, the accent point),
   * merged down the prefab chain. Positions and look-at points are in the
   * model's own space (same as `model`); colours are Source light values,
   * where 1 lights a white surface facing the light to white and the icon
   * rigs run at 1.5-5. Empty for older launchers and for a sticker on its
   * own. The viewer lights the model with these so it matches the item
   * picture (20 Oct 2026).
   */
  lights?: ItemPreviewLight[];
  /** inventory_image_data's override_default_light. */
  lightsOverrideDefault?: boolean;
  /**
   * Sheets whose VTF is flagged CLAMPS / CLAMPT, by URL: [s, t]. Those must
   * not repeat (the Fade gradient, for one). Absent for older launchers.
   */
  clamp?: Record<string, [boolean, boolean]>;
  /**
   * Volume sheets by URL: slice count. Cached as one tall image, the slices
   * stacked top to bottom (the glove detail / grunge stacks).
   */
  volume?: Record<string, number>;
  /** True for gloves: materials carry `glove` and are composited by the character path. */
  gloves?: boolean;
  /**
   * The sticker studio's frames (21 Oct 2026): where each of the gun's ten
   * sticker slots sits before any placement -- the slot's own decal model's
   * frame, in the model's own space (`centre` on the gun, `out` the surface
   * normal there, `up` the art's top, `across` its right, `half` half the
   * art's width at size 1). The studio moves a sticker from here the way
   * csgo_gc moves it (see scene.ts placeStickerFrame). Slots the schema has
   * no decal model for (the sixth and up) borrow slot 0's frame, as csgo_gc
   * does; `borrowed` says so. Absent for knives, gloves, a sticker on its
   * own, first person, and older launchers.
   */
  stickerFrames?: ItemPreviewStickerFrame[];
  /** Anything that was missing; the viewer still draws what it has. */
  notes: string[];
}

/** One sticker slot's own frame on the gun (see ItemPreview.stickerFrames). */
export interface ItemPreviewStickerFrame {
  slot: number;
  centre: [number, number, number];
  out: [number, number, number];
  up: [number, number, number];
  across: [number, number, number];
  half: number;
  borrowed: boolean;
}

/**
 * items/sticker-model's answer: the model the game will make for a placed
 * sticker. `url` is its mesh (as ItemPreviewSticker.url, in the gun's own
 * space), null when there is none. `offGun`: nothing of the gun is under
 * the sticker, so the game shows nothing there at all. `built` false
 * without `offGun`: the game draws a plain decal there instead (`why`).
 */
export interface StickerModelResult {
  slot: number;
  built: boolean;
  offGun: boolean;
  why: string;
  url: string | null;
  vertexCount: number;
  indexCount: number;
  /** Its shading sheet (DDS), as the game baked it. */
  ao: string | null;
}

/** items/preview-loadout's answer: the weapon and the arms, in one space. */
export interface ItemPreviewLoadout {
  weapon: ItemPreview;
  arms: ItemPreview | null;
  weaponName: string;
  /** Empty for the side's default gloves. */
  glovesName: string;
  debug: { weaponBones: number; armsError?: string; animationError?: string; animationsMissing?: string[] };
}

/** One of the icon renderer's lights (items_game inventory_image_data). */
export interface ItemPreviewLight {
  /** "key", "rim" or "accent". */
  name: string;
  /** A spot light (aimed at `lookAt`, with the cones) rather than a point light. */
  spot: boolean;
  /** In the model's own space, Source units. */
  position: [number, number, number];
  lookAt: [number, number, number];
  /** Source light colour / intensity, not clamped to 1. */
  color: [number, number, number];
  innerCone: number;
  outerCone: number;
}

/** The StatTrak counter: one small model, the body plus one mesh per digit. */
/**
 * A mesh's skin (items/preview-loadout). `url`: Float32 x 12 per vertex, in
 * the mesh's vertex order -- the bind pose (px py pz nx ny nz), three
 * weights summing to 1 and three bone indices. Each animation's `url`:
 * Float32 x 12 per bone per frame, the 3x4 row-major skinning matrix
 * (bone-to-model at that frame x pose-to-bone), in Source space.
 */
export interface ItemPreviewSkin {
  url: string;
  vertexCount: number;
  /** The mesh's bones by name, in index order (what `follow` names). */
  bones: string[];
  animations: { name: 'draw' | 'idle' | 'inspect'; sequence: string; fps: number; frames: number; boneCount: number; url: string }[];
}

export interface ItemPreviewStatTrak {
  /** First person: the weapon bone it rides on when the weapon animates. */
  follow?: string;
  kills: number;
  url: string;
  vertexCount: number;
  indexCount: number;
  parts: { material: number; first: number; count: number }[];
  materials: ItemPreviewStatTrakMaterial[];
}

export interface ItemPreviewStatTrakMaterial extends ItemPreviewMaterial {
  /** One decimal place of the count; `base` is already that digit's frame. */
  digit?: boolean;
  /** UnlitGeneric in the game: glows, takes no lighting. */
  unlit?: boolean;
  /** $alphatest: the sheet's alpha cuts the shape out (the knife digits). */
  alphaTest?: boolean;
  /** $color times the StatTrak glow. */
  tint?: [number, number, number];
}

/**
 * A glove hand's material, composited by the game's CustomCharacter shader
 * (custom_character_fxc.h) rather than CustomWeapon. `params` is the kit's
 * VMT verbatim (lower-cased keys, string values as written).
 */
export interface ItemPreviewGlove {
  masks1: string | null;
  baseAlphaPhongMask: boolean;
  baseAlphaEnvMask: boolean;
  bumpAlphaEnvMask: boolean;
  phongTint: [number, number, number];
  /** Whether the hand's own material has a cubemap ($envmap), and its tint. */
  envmap: boolean;
  envmapTint: [number, number, number];
  mirror: boolean;
  materialId: number;
  params?: Record<string, string>;
  textures?: {
    materialMask: string | null;
    ao: string | null;
    grunge: string | null;
    detail: string | null;
    detailNormal: string | null;
    pattern: string | null;
    noise: string | null;
  };
  placement?: {
    offsetX: number; offsetY: number; rotation: number;
    grungeOffsetX: number; grungeOffsetY: number; grungeRotation: number;
    patternScale: number; grungeScale: number;
  };
}

export interface ItemPreviewMaterial {
  name: string;
  /**
   * DDS of the material's $basetexture, or, when the kit paints it and
   * paint_data says BaseTextureOverride, the simplified base the game
   * composites over instead. null when it could not be found.
   */
  base: string | null;
  normal: string | null;
  /** The weapon's $phongexponenttexture (r = exponent, g = albedo tint), if any. */
  exponent: string | null;
  /** The VMT's $phongexponent and $phongboost, for materials without a sheet. */
  phongExponent: number;
  phongBoost: number;
  /**
   * The VMT's $phongalbedoboost (-1 when it has none; the game then uses
   * $phongboost) and $phongalbedotint. The albedo-tinted finishes (anodized,
   * antiqued, gunsmith) take their shine from these.
   */
  phongAlbedoBoost?: number;
  phongAlbedoTint?: boolean;
  /** A material the game draws fully transparent ($alpha 0): skipped. */
  hidden?: boolean;
  /** Present on gloves: the character composite's inputs. */
  glove?: ItemPreviewGlove;
  /** True when the finish is applied to this material. */
  painted: boolean;
  /** The weapon's customization maps, present on paintable materials. */
  custom?: {
    ao: string | null;
    masks: string | null;
    pos: string | null;
    surface: string | null;
    uvScale: number;
    weaponLength: number;
    dim: number;
  };
}

/**
 * One applied sticker: the slot's decal model plus the merged WeaponDecal
 * material the game would build for it (slot base material + sticker kit
 * material), every parameter the shader reads, with the helper's defaults
 * filled in.
 */
export interface ItemPreviewSticker {
  /** First person: the weapon bone the decal rides on when the weapon animates. */
  follow?: string;
  /** -1 for a sticker on its own. */
  slot: number;
  kit: number;
  /** $wearprogress: the slot's scrape, 0 pristine to 1. */
  wear: number;
  /**
   * The mesh to draw the art on: the slot's decal model, or -- for a sticker
   * the player moved (`placement`) -- the model csgo_gc generated for that
   * spot (`generated`). Null for a sticker on its own (drawn on a flat card)
   * and for a placed sticker the game has not made a model for, which comes
   * with a `frame` to project the art from instead.
   */
  url: string | null;
  vertexCount: number;
  indexCount: number;
  /** Where the player put it, when it was moved off its slot's own spot. */
  placement?: StickerPlacement;
  /** True when `url` is the game's own generated model for the placement. */
  generated?: boolean;
  /**
   * A placed sticker without a generated model: where it goes, in the
   * model's own space, already moved by the placement the way csgo_gc moves
   * it. `centre` sits on the gun's surface, `out` is the surface normal
   * there, `up` the art's top and `across` its right, `half` half its width
   * (size included). The viewer projects the art onto the gun from this.
   */
  frame?: {
    centre: [number, number, number];
    out: [number, number, number];
    up: [number, number, number];
    across: [number, number, number];
    half: number;
  } | null;
  /** DDS of the sticker art ($basetexture). */
  texture: string;
  /** The slot's own AO sheet ($aotexture), scratches and paper grunge. */
  ao: string | null;
  scratches: string | null;
  grunge: string | null;
  /** Foil/gold embossing ($normalmap); hologram mask and spectrum. */
  normal: string | null;
  holoMask: string | null;
  holoSpectrum: string | null;
  /** $decalstyle: 1 paper, 2 colour-replace, 3 hologram, 4 foil/gold, 5 anisotropic. */
  style: number;
  colorTint: [number, number, number];
  colorTint2: [number, number, number];
  colorTint3: [number, number, number];
  colorTint4: [number, number, number];
  envmapTint: [number, number, number];
  wearRemapMin: number;
  wearRemapMid: number;
  wearRemapMax: number;
  wearWidthMin: number;
  wearWidthMax: number;
  unwearStrength: number;
  wearBias: number;
  grungeScale: number;
  desatBaseTint: number;
  phongExponent: number;
  phongBoost: number;
  phongAlbedoBoost: number;
  phongAlbedoTint: number;
}

export interface ItemPreviewPaint {
  id: number;
  name: string;
  /** 1 solid, 2 hydrographic, 3 spray, 4 anodized, 5 anodized multicolour,
   *  6 anodized airbrushed, 7 custom paint job, 8 patina, 9 gunsmith. */
  style: number;
  colors: [number, number, number][];
  pattern: string | null;
  patternNormal: string | null;
  scale: number;
  ignoreWeaponSize: boolean;
  /** Placement the paint seed rolled, as the game rolls it. */
  offsetX: number;
  offsetY: number;
  rotation: number;
  /** The scratch and grime sheets' placement, rolled from the same seed. */
  wearScale: number;
  wearOffsetX: number;
  wearOffsetY: number;
  wearRotation: number;
  grungeScale: number;
  grungeOffsetX: number;
  grungeOffsetY: number;
  grungeRotation: number;
  /**
   * The item's float. The game stores it already remapped into the kit's
   * range (an item is minted with RemapValClamped(rand, 0, 1, min, max)), so
   * this is the shader's $wearprogress as-is. wearMin/wearMax are the range.
   */
  wear: number;
  wearMin: number;
  wearMax: number;
  phongExponent: number;
  phongIntensity: number;
  albedoBoost: number;
  pearlescent: number;
  grunge: string | null;
  wearTexture: string | null;
}
