/**
 * What the sticker studio can ask the 3D viewer to do.
 * Split out of scene.ts on 19 Dec 2026, which has the whole story.
 */

import type {
  ItemPreviewSticker, ItemPreviewStickerFrame, StickerPlacement,
} from '../../bridge/types';
import type { StickerFrame } from './stickerPlacement';

/**
 * The sticker studio (21 Oct 2026): the viewer's handle for placing the
 * player's own stickers on the gun it shows. Slots are the gun's ten
 * (ItemPreview.stickerFrames); a sticker set here is drawn projected onto the
 * gun from the frame placeStickerFrame gives it, and moved by changing its
 * placement. Nothing here touches the inventory: the studio page sends the
 * placements to `inventory/craft` when the player presses Make craft.
 */
/**
 * What the game will make of a studio sticker where it sits (items/sticker-model,
 * 22 Oct 2026): its model, or nothing at all when no part of the gun is under it.
 */
export type StudioExact =
  | { offGun: true }
  | { offGun: false; url: string; vertexCount: number; indexCount: number; ao: string | null };

/** A charm for the studio to draw (StudioHandle.setCharm). `kind` 1 Dog Tag, 2 Sticker Slab. */
export interface StudioCharm {
  kind: number;
  across: number;
  up: number;
  rotate: number;
  out: number;
  /** A slab's sticker. */
  sticker?: ItemPreviewSticker;
  /** A CS2 charm's pattern, 0 to 100000: its colours as in CS2 (8 Dec 2026). */
  pattern?: number;
}

export interface StudioHandle {
  /** The slots the gun has frames for, in slot order. */
  frames: ItemPreviewStickerFrame[];
  /** Adds (or replaces) the sticker in `slot`. Resolves once it is drawn; false when the art would not load. */
  /**
   * `onSlot` (11 Dec 2026, standard spots): the sticker is placed from its own
   * slot's frame instead of slot 0's, so its placement is already the one the
   * game keeps, and at the start (no slide, turn or size) it sits exactly on
   * that slot's standard spot, as the game puts a sticker applied the normal way.
   */
  setSticker(slot: number, material: ItemPreviewSticker, placement: StickerPlacement, onSlot?: boolean): Promise<boolean>;
  /** Moves, turns or scales the sticker in `slot`. Cheap: the decal is projected again (and any exact model dropped). */
  setPlacement(slot: number, placement: StickerPlacement): void;
  /**
   * The model the game will make for `slot`'s sticker where it now sits,
   * drawn in place of the projected art (22 Oct 2026): the shape the game
   * will draw, made by the game's own code. `{ offGun: true }`: the game
   * shows nothing there -- the art is hidden (it can still be grabbed and
   * dragged back) and its outline turns red. Null goes back to the
   * projection. Resolves false when the model would not load, or the sticker
   * moved meanwhile.
   */
  setExact(slot: number, exact: StudioExact | null): Promise<boolean>;
  removeSticker(slot: number): void;
  /** The placed frame of `slot`'s sticker, in the model's own space (what the craft will show), or null. */
  frameOf(slot: number): StickerFrame | null;
  /**
   * `slot`'s sticker's placement as the game keeps it -- relative to that
   * slot's own frame -- for Make craft. The studio places every sticker from
   * slot 0's frame (so turn and size mean the same on all of them); this
   * converts. Null when the slot holds no studio sticker.
   */
  slotPlacement(slot: number): StickerPlacement | null;
  /**
   * The across / up that put `slot`'s sticker centre under the pointer (client
   * coordinates), or null when the pointer is off the gun. The caller adds the
   * grab offset it took on the press, so a sticker does not jump to the cursor.
   */
  placementAt(slot: number, clientX: number, clientY: number): { across: number; up: number } | null;
  /** The studio sticker under the pointer, or null. */
  stickerAt(clientX: number, clientY: number): number | null;
  /**
   * Of `candidates`, the slot whose standard spot is nearest the point on the
   * gun under the pointer (11 Dec 2026), or null when the pointer is off the gun.
   */
  slotNear(clientX: number, clientY: number, candidates: readonly number[]): number | null;
  /**
   * The standard spots of `slots` marked on the gun as faint boxes (11 Dec
   * 2026), `target` among them in gold: where a sticker can go in standard
   * placing. An empty list takes them all away.
   */
  setSpotMarkers(slots: readonly number[], target?: number | null): void;
  /** Which sticker is being edited: its frame is outlined on the gun. */
  setSelected(slot: number | null): void;
  /** The gun's wireframe over the finish, for placing by its edges. */
  setGrid(on: boolean): void;
  /** Every placed sticker's frame outlined on the gun (the selected one always is), for lining them up. */
  setOutlines(on: boolean): void;
  /**
   * The gun as it was before anything in the studio (20 Dec 2026): the new
   * stickers, their boxes and the spot markers away, the scraped ones back.
   * Only what is drawn: nothing placed is lost.
   */
  setBefore(on: boolean): void;
  /** Called after every picture drawn, for labels kept over the gun. */
  onDrawn(after: (() => void) | null): void;
  /**
   * Where the number of `slot` goes over the canvas, in its own pixels: the
   * corner of the new sticker there, of the one already on the gun, or of the
   * empty standard spot. Null when it is on the side facing away.
   */
  labelAt(slot: number, what: 'new' | 'fixed' | 'spot'): { x: number; y: number } | null;
  /**
   * Where a sticker sits (20 Dec 2026): its middle in the model's own space,
   * half its width, and whether it is on the side of the gun the first view
   * does not show. Null when there is none.
   */
  where(slot: number, what: 'new' | 'fixed'): { centre: [number, number, number]; half: number; back: boolean } | null;
  /** Takes the view close to that sticker, round the gun when it is on the other side. False when there is none. */
  lookAt(slot: number, what: 'new' | 'fixed'): boolean;
  /** The whole gun, filling the space, from the front or the back; with nothing said, the side it last was. */
  wholeGun(back?: boolean): void;
  /** True while the view shows the gun's other side. */
  fromBack(): boolean;
  /**
   * Where a new sticker starts when it is placed freely (20 Dec 2026): a spot
   * on the gun with no sticker on it already. `free` are the slots it may
   * take, `kept` the slots whose stickers stay on the gun. A standard spot of
   * one of the free slots is taken when there is one (`onSlot`), else a place
   * beside the others. Null when `free` is empty.
   */
  freeStart(free: readonly number[], kept: readonly number[]): { slot: number; onSlot: boolean; across: number; up: number } | null;
  /** Shows or hides the sticker already on the gun in `slot` (hidden while it is marked to be scraped off). */
  setExistingVisible(slot: number, visible: boolean): void;
  /**
   * The charm or sticker slab on the gun (6 Dec 2026), hung where the game
   * hangs it (client_stickers.cpp RunCharmJob): from slot 0's frame slid by
   * `across` / `up`, its loop on the gun's surface there, straight down the
   * gun, turned about the vertical by `rotate`, `out` off the surface. Null
   * takes it away. Resolves false when a slab's sticker art would not load.
   */
  setCharm(charm: StudioCharm | null): Promise<boolean>;
  /** True when the pointer is over the charm (for dragging it). */
  charmAt(clientX: number, clientY: number): boolean;
  /**
   * Where the pointer meets the flat of slot 0's frame, as across / up: never
   * lost off the edge of the gun, so a charm hanging below it can be dragged.
   */
  charmPlaneAt(clientX: number, clientY: number): { across: number; up: number } | null;
  /** Orbit on or off (off while a sticker is dragged); the turntable stops for good either way. */
  setOrbit(enabled: boolean): void;
  /** The view as drawn, as a PNG data URL. */
  snapshot(): string;
  /** The canvas, for the page's own pointer handling. */
  canvas: HTMLCanvasElement;
}
