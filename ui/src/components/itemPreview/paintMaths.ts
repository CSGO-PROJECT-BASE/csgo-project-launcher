/**
 * The wear, texture and colour sums those shaders are fed, and the highlight of a painted gun.
 * Split out of scene.ts on 19 Dec 2026, which has the whole story.
 */
import * as THREE from 'three';

import type {
  ItemPreviewSticker,
} from '../../bridge/types';
import { srgbChannelToLinear } from './gloves';

/**
 * weapondecal_dx9_helper: the sticker's wear remapped "along a simple bezier
 * parabola" into the slot's range, biased by the sticker's own $wearbias.
 */
export function stickerWear(s: ItemPreviewSticker): { remapped: number; width: number } {
  const x = Math.min(1, Math.max(0, s.wear));
  let remapped = 2 * (1 - x) * x * s.wearRemapMid + x * x;
  remapped *= s.wearRemapMax - s.wearRemapMin;
  remapped += s.wearRemapMin;
  remapped += x * x * s.wearBias;
  const width = s.wearWidthMin + (s.wearWidthMax - s.wearWidthMin) * x;
  return { remapped, width };
}

/**
 * SetVertexShaderTextureScaledTransformRotate: the sticker's pattern UV is
 * scaled and rotated about the sheet's centre: uv' = s * R(deg) * (uv - 0.5) + 0.5.
 */
export function stickerTransform(scale: number, degrees: number): [THREE.Vector4, THREE.Vector4] {
  const r = THREE.MathUtils.degToRad(degrees);
  const c = Math.cos(r), s = Math.sin(r);
  return [
    new THREE.Vector4(scale * c, -scale * s, 0, 0.5 - 0.5 * scale * (c - s)),
    new THREE.Vector4(scale * s, scale * c, 0, 0.5 - 0.5 * scale * (s + c)),
  ];
}

/** A kit colour (0-255 sRGB) as the shader wants it: linear, as SrgbGammaToLinear does. */
export function srgbToLinear(rgb: [number, number, number]): THREE.Vector3 {
  return new THREE.Vector3(...rgb.map((c) => srgbChannelToLinear(c / 255)) as [number, number, number]);
}

/**
 * Source's "scale s s translate tx ty rotate deg" texture transform, exactly
 * as the engine builds it (cmaterial.cpp, CreateMatrixMaterialVarFromKeyValue):
 *
 *   M = T(t - 0.5) * S(s) * Rz(deg) * T(vOffset),
 *   vOffset = Vector2DRotate((0.5/s, 0.5/s), -deg)
 *
 * On paper the two centre terms cancel and M is just s*R*uv + t. They do
 * not cancel in the game, because Vector2DRotate is called with its output
 * aliasing its input: the y component is computed from the already-rotated
 * x. Every skin ever minted was composited through that, so it is copied
 * here deliberately -- without it the pattern lands a long way from where
 * the game puts it (verified against in-game AK-47 Case Hardened seeds 321,
 * 670, 179, 151, 750, 760, 363). The game also formats the numbers with
 * "%.2f" before parsing them back, so they are rounded the same way.
 * Two rows, laid out as the vertex shader constants are.
 */
export function textureTransform(scale: number, tx: number, ty: number, degrees: number, rotateDecimals = 2): [THREE.Vector4, THREE.Vector4] {
  const two = (x: number) => Math.round(x * 100) / 100;
  // (the glove composite writes its rotation with "%.6f" instead)
  const rot = Math.pow(10, rotateDecimals);
  scale = two(scale); tx = two(tx); ty = two(ty); degrees = Math.round(degrees * rot) / rot;
  const r = THREE.MathUtils.degToRad(degrees);
  const c = Math.cos(r), s = Math.sin(r);
  // Vector2DRotate(vOffset, -angle, vOffset), with the aliasing bug.
  const inv = scale !== 0 ? 0.5 / scale : 0.5;
  const ca = Math.cos(-r), sa = Math.sin(-r);
  const ox = inv * ca - inv * sa;
  const oy = ox * sa + inv * ca;
  // s * R * (uv + vOffset) + (t - 0.5)
  const cx = scale * (c * ox - s * oy) + tx - 0.5;
  const cy = scale * (s * ox + c * oy) + ty - 0.5;
  return [new THREE.Vector4(scale * c, -scale * s, 0, cx), new THREE.Vector4(scale * s, scale * c, 0, cy)];
}

/**
 * Source's albedo-tinted phong on a MeshPhysicalMaterial. The surface
 * sheet's "metalness" is the strength of the tinted highlight. Stock PBR
 * would take the diffuse away from a metal and let it mirror the room;
 * Source does neither: the diffuse stays, the highlight is the albedo's hue,
 * and a composited weapon has no cubemap at all. So: keep the diffuse,
 * point the direct-light F0 at the hue, and let the environment see the
 * tint only faintly (a cue that the finish is glossy).
 */
export const tintedPhongPatch = (shader: THREE.WebGLProgramParametersWithUniforms) => {
  shader.fragmentShader = shader.fragmentShader
    .replace('#include <lights_physical_fragment>', /* glsl */ `
      #include <lights_physical_fragment>
      material.diffuseContribution = diffuseColor.rgb;
      float csMaxc = max(diffuseColor.r, max(diffuseColor.g, diffuseColor.b));
      vec3 csHue = csMaxc > 1e-4 ? diffuseColor.rgb / csMaxc : vec3(0.0);
      material.specularColorBlended = mix(material.specularColor, csHue, metalnessFactor);
      material.specularF90 = 1.0;
    `)
    .replace('#include <lights_fragment_begin>', /* glsl */ `
      #include <lights_fragment_begin>
      material.diffuseColor = csHue;
      material.metalness = metalnessFactor * 0.3;
    `);
};
