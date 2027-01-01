/**
 * Where a sticker sits when the player moves it in the sticker studio.
 * Split out of scene.ts on 19 Dec 2026, which has the whole story.
 */
import * as THREE from 'three';

import type {
  ItemPreviewSticker, ItemPreviewStickerFrame, StickerPlacement,
} from '../../bridge/types';

// -- the sticker studio's placement maths ------------------------------------

/** A sticker's frame on the gun, in the model's own space (see ItemPreviewSticker.frame). */
export type StickerFrame = NonNullable<ItemPreviewSticker['frame']>;

/** The gun's surface under a point: where a ray along -out lands, and the normal there. */
export type SurfaceProbe = (from: THREE.Vector3, out: THREE.Vector3) => { point: THREE.Vector3; normal: THREE.Vector3 } | null;

/**
 * The probe placeStickerFrame settles a sticker with: the nearest
 * front-facing triangle of the gun along -out, within `reach` either side
 * of the point (item_preview.cpp surface_under, reach 3). `geometry` is the
 * gun as the viewer holds it -- moved to its centre -- so points go in and
 * come out shifted by `center`, and the answer is in the model's own space.
 */
export function surfaceProbe(geometry: THREE.BufferGeometry, center: THREE.Vector3, reach = 3): SurfaceProbe {
  const probe = new THREE.Mesh(geometry, new THREE.MeshBasicMaterial({ side: THREE.FrontSide }));
  probe.updateMatrixWorld(true);
  const raycaster = new THREE.Raycaster();
  raycaster.near = 0;
  raycaster.far = reach * 2;
  return (from, out) => {
    const direction = out.clone().normalize();
    const origin = from.clone().sub(center).addScaledVector(direction, reach);
    raycaster.set(origin, direction.negate());
    const hit = raycaster.intersectObject(probe, false)[0];
    if (!hit) return null;
    const normal = (hit.normal ?? hit.face?.normal ?? out).clone().normalize();
    return { point: hit.point.clone().add(center), normal };
  };
}

/**
 * Where a sticker goes from its slot's own frame, as csgo_gc moves it
 * (client_stickers.cpp WrapFor; item_preview.cpp placed_sticker_json is the
 * same port, so the studio shows what the inspect will show): slide along
 * the slot's across and up, settle on the gun's surface there, lay the up
 * onto that surface, turn, then scale.
 */
export function placeStickerFrame(frame: StickerFrame, placement: StickerPlacement, surface: SurfaceProbe): StickerFrame {
  const vec = (v: [number, number, number]) => new THREE.Vector3(v[0], v[1], v[2]);
  const frameOut = vec(frame.out).normalize();
  const frameUp = vec(frame.up);
  let centre = vec(frame.centre).addScaledVector(vec(frame.across), placement.across).addScaledVector(frameUp, placement.up);
  let out = frameOut.clone();
  const hit = surface(centre, frameOut);
  if (hit) {
    centre = hit.point;
    out = hit.normal;
  }
  let up = frameUp.clone().addScaledVector(out, -frameUp.dot(out));
  if (up.lengthSq() < 1e-12) up = frameUp.clone();
  up.normalize();
  const side = new THREE.Vector3().crossVectors(up, out);
  const radians = THREE.MathUtils.degToRad(placement.rotate);
  up.multiplyScalar(Math.cos(radians)).addScaledVector(side, Math.sin(radians)).normalize();
  const across = new THREE.Vector3().crossVectors(up, out);
  const size = Math.min(2, Math.max(0.5, placement.size));
  return {
    centre: [centre.x, centre.y, centre.z],
    out: [out.x, out.y, out.z],
    up: [up.x, up.y, up.z],
    across: [across.x, across.y, across.z],
    half: frame.half * size,
  };
}

/** True when two slot frames are the same frame (a borrowed slot's is slot 0's). */
export function sameFrame(a: ItemPreviewStickerFrame, b: ItemPreviewStickerFrame): boolean {
  const close = (x: number[], y: number[]) => x.every((value, i) => Math.abs(value - (y[i] ?? 0)) < 1e-5);
  return close(a.centre, b.centre) && close(a.out, b.out) && close(a.up, b.up) && Math.abs(a.half - b.half) < 1e-5;
}

/** The sticker studio's placement ranges: what csgo_gc stores (across +-32, up +-16, size 0.5-2). */
export const STICKER_PLACEMENT_RANGE = { across: 32, up: 16, sizeMin: 0.5, sizeMax: 2 } as const;
