/**
 * The lights, from the game's own item picture set-up.
 * Split out of scene.ts on 19 Dec 2026, which has the whole story.
 */
import * as THREE from 'three';

import type {
  ItemPreviewLight,
} from '../../bridge/types';

// -- the game's lighting ----------------------------------------------------

/** The lights the schema's weapon_base gives every weapon, for a preview that sent none. */
export const DEFAULT_ICON_LIGHTS: ItemPreviewLight[] = [
  { name: 'key', spot: true, position: [-120, 120, 180], lookAt: [0, 0, 0], color: [2, 2.1, 2.3], innerCone: 0.5, outerCone: 1 },
  { name: 'rim', spot: true, position: [10, -90, -60], lookAt: [0, 0, 0], color: [3, 5, 5], innerCone: 0.04, outerCone: 0.5 },
];

/**
 * Which frame the schema's light positions are read in. The icon renderer
 * (client.dll's CRenderToRTHelper) draws the WORLD model at the identity in
 * its "default" pose -- the weapon along +X, muzzle at +X, left side (the
 * sticker side) at +Y, Z up -- and sets the lights from inventory_image_data
 * as plain world-space lights. So:
 *  - 'viewmodel': the viewer shows the first-person model, which lies along
 *    -Y (muzzle at -Y), left side at +X, Z up: the world frame turned a
 *    quarter about Z, (x, y, z) -> (y, -x, z).
 *  - 'worldmodel': the viewer shows a world model (knives): the frame itself.
 *  - 'frontal': no such frame (a sticker card, the glove icon model): the
 *    rig is laid out as the icon camera sees it, the icon's lit side turned
 *    to face +Z (toward the viewer's first camera).
 */
export type IconRigFrame = 'viewmodel' | 'worldmodel' | 'frontal';

interface IconLightRig {
  rig: THREE.Group;
  key: THREE.SpotLight | null;
  /** Key light to its target, in model units: the shadow camera's range is set about it. */
  shadowDistance: number;
  /** The model axis (three.js, under the pivot) the rig is mirrored across to follow the camera. */
  mirrorAxis: 'x' | 'z';
  /** Which way along that axis the game's icon camera stands (the side the rig lights as given). */
  mirrorSign: 1 | -1;
  /** Puts the rig on the given side of its mirror plane (+1: where the game's icon has it). */
  setSide(side: 1 | -1): void;
}

/**
 * The game's icon lights, standing in the MODEL's frame as they do in the
 * icon renderer. Source light values become three.js intensities (Source
 * lights a surface by albedo x colour x N.L with no 1/pi, three.js by
 * albedo/pi x intensity x N.L, so intensity = pi x colour); spots keep their
 * cones (Source's inner/outer are half-angles in radians, as the shader
 * compares their cosines with the spot axis; no distance falloff, as the
 * icon renderer's lights have attenuation 1/0/0). The positions are read
 * about the model's centre (the schema gives them about the world model's
 * origin, a few units from the centre; at 100-250 units out that is a degree
 * or two).
 *
 * Fixed to the model, the lights light the item exactly as the icon does
 * from the icon's side, whatever the camera does -- the irradiance on a
 * surface does not depend on where the camera is. The icon rig only lights
 * ONE side, though (the key stands behind-left-above, the cyan rim right-
 * below-behind), so when the camera goes round to the other side the rig
 * is mirrored across the model's length plane (setSide), where the two
 * views that straddle the flip -- straight down the muzzle or the stock --
 * are lit the same by both.
 *
 * Before this the viewer placed the same lights relative to the CAMERA,
 * which left the key almost in the screen plane: a surface facing the
 * camera got a tenth of what the icon's side gets, and a dark finish (the
 * 32/255 frame of a Candy Apple or an Ironwork) went black (20 Oct 2026).
 */
export function buildIconLightRig(lights: ItemPreviewLight[], frame: IconRigFrame, radius: number): IconLightRig {
  const rig = new THREE.Group();
  // Schema (world-model Source space) -> three.js under the pivot. The mesh
  // itself is turned Source -> three by (x, y, z) -> (x, z, -y).
  const toThree = (v: [number, number, number]): THREE.Vector3 => {
    switch (frame) {
      case 'viewmodel': return new THREE.Vector3(v[1], v[2], v[0]);
      case 'worldmodel': return new THREE.Vector3(v[0], v[2], -v[1]);
      default: return new THREE.Vector3(-v[0], v[2], v[1]);
    }
  };
  // The lit side: a viewmodel's +X, a world model's Source +Y (-Z here), the
  // frontal layout's +Z.
  const mirrorAxis: 'x' | 'z' = frame === 'viewmodel' ? 'x' : 'z';
  const mirrorSign: 1 | -1 = frame === 'worldmodel' ? -1 : 1;
  const placed: { object: THREE.Object3D; base: THREE.Vector3 }[] = [];
  let key: THREE.SpotLight | null = null;
  let shadowDistance = radius * 4;
  for (const light of lights) {
    const strength = Math.max(light.color[0], light.color[1], light.color[2]);
    if (strength <= 0) continue;
    const color = new THREE.Color(light.color[0] / strength, light.color[1] / strength, light.color[2] / strength);
    const intensity = strength * Math.PI;
    const position = toThree(light.position);
    if (light.spot) {
      const outer = Math.min(Math.PI / 2, light.outerCone > 0 ? light.outerCone : 1);
      const inner = Math.min(light.innerCone > 0 ? light.innerCone : outer, outer);
      const spot = new THREE.SpotLight(color, intensity, 0, outer, 1 - inner / outer, 0);
      spot.position.copy(position);
      spot.target.position.copy(toThree(light.lookAt));
      rig.add(spot);
      rig.add(spot.target);
      placed.push({ object: spot, base: position.clone() }, { object: spot.target, base: spot.target.position.clone() });
      if (light.name === 'key' || key === null) {
        key = spot;
        shadowDistance = position.distanceTo(spot.target.position);
      }
    } else {
      const point = new THREE.PointLight(color, intensity, 0, 0);
      point.position.copy(position);
      rig.add(point);
      placed.push({ object: point, base: position.clone() });
    }
  }
  const setSide = (side: 1 | -1) => {
    for (const { object, base } of placed) {
      object.position.copy(base);
      object.position[mirrorAxis] = base[mirrorAxis] * side;
    }
  };
  return { rig, key, shadowDistance, mirrorAxis, mirrorSign, setSide };
}

// -- placed stickers --------------------------------------------------------
