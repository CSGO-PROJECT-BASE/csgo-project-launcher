/**
 * Stickers on the 3D preview: projecting one onto the gun and baking its material.
 * Split out of scene.ts on 19 Dec 2026, which has the whole story.
 */
import * as THREE from 'three';
import { DDSLoader } from 'three/examples/jsm/loaders/DDSLoader.js';
import { DecalGeometry } from 'three/examples/jsm/geometries/DecalGeometry.js';

import type {
  ItemPreviewSticker,
} from '../../bridge/types';
import { COMPOSITE_VERTEX_QUAD, STICKER_FRAGMENT } from './compositeShaders';
import { loadTexture } from './loading';
import type { TextureCache } from './loading';
import { srgbToLinear, stickerTransform, stickerWear } from './paintMaths';

/**
 * A sticker the player moved and the game has not made a model for: the art
 * projected flat onto the gun from its frame (what csgo_gc's own projector
 * does since build 171), with three's DecalGeometry. The frame comes in the
 * model's own space; `mesh` is the weapon as placed in the scene, whose world
 * transform the decal is built in. Triangles facing away from the sticker
 * (past 84 degrees, the game's limit) are dropped: DecalGeometry keeps every
 * triangle inside its box, which on a receiver would paper the inside of the
 * far wall too. The texture's v runs down the sticker, DecalGeometry's up.
 */
export function projectSticker(mesh: THREE.Mesh, frame: NonNullable<ItemPreviewSticker['frame']>, center: THREE.Vector3): THREE.BufferGeometry | null {
  const local = (v: [number, number, number]) => new THREE.Vector3(v[0] - center.x, v[1] - center.y, v[2] - center.z);
  const dir = (v: [number, number, number]) => new THREE.Vector3(v[0], v[1], v[2]).normalize();
  mesh.updateMatrixWorld(true);
  const position = mesh.localToWorld(local(frame.centre));
  const across = dir(frame.across).transformDirection(mesh.matrixWorld);
  const up = dir(frame.up).transformDirection(mesh.matrixWorld);
  const out = dir(frame.out).transformDirection(mesh.matrixWorld);
  const basis = new THREE.Matrix4().makeBasis(across, up, out);
  const orientation = new THREE.Euler().setFromRotationMatrix(basis);
  const width = Math.max(0.1, frame.half * 2);
  // How far through the surface the projection reaches, either side: enough
  // for a sticker across a step, not enough to reach the far side of a
  // receiver.
  const depth = Math.max(0.5, frame.half * 0.8);
  const projected = new DecalGeometry(mesh, position, orientation, new THREE.Vector3(width, width, depth));
  const positions = projected.getAttribute('position');
  const normals = projected.getAttribute('normal');
  const uvs = projected.getAttribute('uv');
  if (!positions || positions.count < 3) {
    projected.dispose();
    return null;
  }
  const keptPositions: number[] = [];
  const keptNormals: number[] = [];
  const keptUvs: number[] = [];
  const a = new THREE.Vector3(), b = new THREE.Vector3(), c = new THREE.Vector3(), n = new THREE.Vector3();
  const limit = Math.cos(THREE.MathUtils.degToRad(84));
  for (let i = 0; i + 2 < positions.count; i += 3) {
    a.fromBufferAttribute(positions, i);
    b.fromBufferAttribute(positions, i + 1);
    c.fromBufferAttribute(positions, i + 2);
    n.copy(b).sub(a).cross(c.clone().sub(a));
    if (n.lengthSq() < 1e-12) continue;
    n.normalize();
    // The geometric normal decides; a mirrored half of a mesh winds the other
    // way, so the smoothed normals settle the sign when they disagree.
    let facing = n.dot(out);
    if (normals) {
      const smooth = new THREE.Vector3().fromBufferAttribute(normals, i)
        .add(new THREE.Vector3().fromBufferAttribute(normals, i + 1))
        .add(new THREE.Vector3().fromBufferAttribute(normals, i + 2));
      if (smooth.lengthSq() > 1e-12 && smooth.normalize().dot(out) * facing < 0) facing = -facing;
    }
    if (facing < limit) continue;
    for (let k = 0; k < 3; k++) {
      keptPositions.push(positions.getX(i + k), positions.getY(i + k), positions.getZ(i + k));
      if (normals) keptNormals.push(normals.getX(i + k), normals.getY(i + k), normals.getZ(i + k));
      if (uvs) keptUvs.push(uvs.getX(i + k), 1 - uvs.getY(i + k));
    }
  }
  projected.dispose();
  if (keptPositions.length < 9) return null;
  const geometry = new THREE.BufferGeometry();
  geometry.setAttribute('position', new THREE.Float32BufferAttribute(keptPositions, 3));
  if (keptNormals.length === keptPositions.length) {
    geometry.setAttribute('normal', new THREE.Float32BufferAttribute(keptNormals, 3));
  } else {
    geometry.computeVertexNormals();
  }
  if (keptUvs.length * 3 === keptPositions.length * 2) {
    geometry.setAttribute('uv', new THREE.Float32BufferAttribute(keptUvs, 2));
  }
  return geometry;
}

// -- sticker materials -------------------------------------------------------

/** A sticker's baked, lit material: what the game's WeaponDecal pass makes of the art. */
export interface StickerBake {
  material: THREE.MeshPhysicalMaterial;
  /** A sticker on its own: the card's back, the paper backing cut to the same outline. */
  backing: THREE.MeshStandardMaterial | null;
  /** The art's embossing sheet, when it has one (a decal mesh then wants tangents). */
  normal: THREE.Texture | null;
}

interface StickerBaker {
  /**
   * Bakes one sticker's material; null when its art could not be loaded.
   * `fresh`: unscraped and with no slot sheets, as a sticker just put on
   * (the sticker studio): the art comes from the sticker item on its own,
   * which has no slot AO, and the slot's wear remap (0.8 at no wear) over
   * a flat cavity would scrape all of it away.
   */
  bake(sticker: ItemPreviewSticker, onCard: boolean, fresh?: boolean): Promise<StickerBake | null>;
}

/**
 * Bakes sticker materials the way the game's WeaponDecal pass does: the art
 * tinted, worn and scratched into a colour sheet and a surface sheet (two
 * quad passes of STICKER_FRAGMENT), which a MeshPhysicalMaterial then wears.
 * Source textures go through `cache` and the ones a live material keeps
 * using (embossing, hologram sheets) are noted in `kept`, so the caller's
 * sweep of the cache frees the rest. Split out of buildItem on 21 Oct 2026
 * for the sticker studio, which bakes a material for each sticker the
 * player picks up after the gun is already standing in the scene.
 */
export function createStickerBaker(
  renderer: THREE.WebGLRenderer,
  disposables: { dispose(): void }[],
  keyDirView: THREE.Vector3,
  loader: DDSLoader,
  cache: TextureCache,
  kept: Set<THREE.Texture>,
): StickerBaker {
  const quadScene = new THREE.Scene();
  const quadCamera = new THREE.OrthographicCamera(-1, 1, 1, -1, 0, 1);
  const quad = new THREE.Mesh(new THREE.PlaneGeometry(2, 2));
  quadScene.add(quad);
  disposables.push(quad.geometry);
  const halfFloat = renderer.extensions.has('EXT_color_buffer_float') || renderer.extensions.has('EXT_color_buffer_half_float');
  // One set of uniform holders, their values set per bake, and one bake
  // material per pass compiled once and reused: a fresh ShaderMaterial per
  // sticker made three.js compile the shader again for the next one.
  const u = {
    uBase: { value: null as THREE.Texture | null },
    uAo: { value: null as THREE.Texture | null }, uHasAo: { value: false },
    uScratches: { value: null as THREE.Texture | null }, uHasScratches: { value: false },
    uGrunge: { value: null as THREE.Texture | null }, uHasGrunge: { value: false },
    uStyle: { value: 0 },
    uTint: { value: new THREE.Vector3(1, 1, 1) },
    uTint2: { value: new THREE.Vector3(1, 1, 1) },
    uTint3: { value: new THREE.Vector3(1, 1, 1) },
    uTint4: { value: new THREE.Vector3(1, 1, 1) },
    uTintLerpBase: { value: 0 },
    uWearAmt: { value: 0 },
    uWearWidth: { value: 0 },
    uWearRemapped: { value: 0 },
    uUnWearStrength: { value: 0 },
    uGrungeScale: { value: 1 },
    uPatXf0: { value: new THREE.Vector4() }, uPatXf1: { value: new THREE.Vector4() },
    uAspect: { value: 1 },
    uRoughness: { value: 1 },
    uMetalness: { value: 0 },
    uSpecular: { value: 0 },
  };
  const passes = [0, 1, 2].map((mode) => {
    const material = new THREE.ShaderMaterial({
      vertexShader: COMPOSITE_VERTEX_QUAD, fragmentShader: STICKER_FRAGMENT,
      depthTest: false, depthWrite: false, blending: THREE.NoBlending,
      uniforms: { ...u, uMode: { value: mode } },
    });
    disposables.push(material);
    return material;
  });

  async function bake(sticker: ItemPreviewSticker, onCard: boolean, fresh = false): Promise<StickerBake | null> {
    // Nothing of it wears: a sticker on its own, or one the studio just put on.
    const unworn = onCard || fresh;
    const [art, ao, scratches, grunge, normal, holoMask, holoSpectrum] = await Promise.all([
      loadTexture(loader, cache, sticker.texture, false),
      loadTexture(loader, cache, sticker.ao, false),
      loadTexture(loader, cache, sticker.scratches, true),
      loadTexture(loader, cache, sticker.grunge, true),
      loadTexture(loader, cache, sticker.normal, false),
      loadTexture(loader, cache, sticker.holoMask, false),
      loadTexture(loader, cache, sticker.holoSpectrum, true),
    ]);
    if (!art) return null;
    const artImage = art.image as { width?: number; height?: number } | undefined;
    const targetSize = Math.max(128, Math.min(1024, Math.max(artImage?.width ?? 512, artImage?.height ?? 0)));
    // On a weapon the slot's decal is square and a wide sheet is fitted
    // into it; the card is already the art's shape.
    const aspect = onCard ? 1 : artImage?.width && artImage?.height ? artImage.width / artImage.height : 1;
    const options: THREE.RenderTargetOptions = {
      type: halfFloat ? THREE.HalfFloatType : THREE.UnsignedByteType,
      generateMipmaps: true,
      minFilter: THREE.LinearMipmapLinearFilter,
      magFilter: THREE.LinearFilter,
      depthBuffer: false,
    };
    const colourTarget = new THREE.WebGLRenderTarget(targetSize, targetSize, options);
    const surfaceTarget = new THREE.WebGLRenderTarget(targetSize, targetSize, options);
    disposables.push(colourTarget, surfaceTarget);

    // Source phong -> PBR for the sticker: paper (exponent 1, boost 1) is a
    // soft sheen; foil and gold (exponent 6, boost 40, albedo tint 1) are
    // tinted metal with strong reflections ($envmaptint 16).
    // A sticker that was never stuck on anything has no scrape, and no
    // slot to lend it an AO sheet or scratches: nothing of it wears.
    const { remapped, width } = unworn ? { remapped: 0, width: sticker.wearWidthMin } : stickerWear(sticker);
    const foil = sticker.style === 4 || sticker.style === 5;
    const e = Math.max(1, sticker.phongExponent);
    const roughness = Math.min(1, Math.max(0.1, Math.sqrt(2 / (e + 2))));
    const metalness = foil ? Math.min(1, sticker.phongAlbedoTint) : 0;
    const specular = Math.min(1, Math.max(0.05, sticker.phongBoost / 20));
    const envLum = (sticker.envmapTint[0] + sticker.envmapTint[1] + sticker.envmapTint[2]) / 3;
    const patXf = stickerTransform(1, 0);
    u.uBase.value = art;
    u.uAo.value = unworn ? null : ao; u.uHasAo.value = !unworn && ao !== null;
    u.uScratches.value = unworn ? null : scratches; u.uHasScratches.value = !unworn && scratches !== null;
    u.uGrunge.value = grunge; u.uHasGrunge.value = grunge !== null;
    u.uStyle.value = sticker.style;
    u.uTint.value.copy(srgbToLinear(sticker.colorTint));
    u.uTint2.value.copy(srgbToLinear(sticker.colorTint2));
    u.uTint3.value.copy(srgbToLinear(sticker.colorTint3));
    u.uTint4.value.copy(srgbToLinear(sticker.colorTint4));
    u.uTintLerpBase.value = sticker.desatBaseTint;
    u.uWearAmt.value = unworn ? 0 : Math.min(1, Math.max(0, sticker.wear));
    u.uWearWidth.value = width;
    u.uWearRemapped.value = remapped;
    u.uUnWearStrength.value = sticker.unwearStrength;
    u.uGrungeScale.value = sticker.grungeScale;
    u.uPatXf0.value.copy(patXf[0]); u.uPatXf1.value.copy(patXf[1]);
    u.uAspect.value = aspect;
    u.uRoughness.value = roughness;
    u.uMetalness.value = metalness;
    u.uSpecular.value = specular;
    // The card's back: the paper backing, cut to the same outline.
    const backTarget = onCard ? new THREE.WebGLRenderTarget(targetSize, targetSize, options) : null;
    if (backTarget) disposables.push(backTarget);
    const jobs: [THREE.WebGLRenderTarget, number][] = [[colourTarget, 0], [surfaceTarget, 1]];
    if (backTarget) jobs.push([backTarget, 2]);
    const previousTarget = renderer.getRenderTarget();
    for (const [target, mode] of jobs) {
      quad.material = passes[mode]!;
      renderer.setRenderTarget(target);
      renderer.setClearColor(0x000000, 0);
      renderer.clear();
      renderer.render(quadScene, quadCamera);
    }
    renderer.setRenderTarget(previousTarget);

    const material = new THREE.MeshPhysicalMaterial({
      map: colourTarget.texture,
      roughnessMap: surfaceTarget.texture,
      metalnessMap: surfaceTarget.texture,
      specularIntensityMap: surfaceTarget.texture,
      roughness: 1,
      metalness: 1,
      specularIntensity: 1,
      envMapIntensity: Math.min(1.5, Math.max(0.05, envLum * 0.6)),
      transparent: true,
      alphaTest: 0.5,
      depthWrite: false,
      // On the card only the front is the sticker; the back is its paper.
      side: onCard ? THREE.FrontSide : THREE.DoubleSide,
      polygonOffset: true,
      polygonOffsetFactor: -2,
      polygonOffsetUnits: -2,
    });
    let backing: THREE.MeshStandardMaterial | null = null;
    if (backTarget) {
      backing = new THREE.MeshStandardMaterial({
        map: backTarget.texture,
        alphaTest: 0.5,
        side: THREE.BackSide,
        roughness: 0.85,
        metalness: 0,
      });
      disposables.push(backing);
    }
    if (normal && foil) {
      material.normalMap = normal;
      material.normalScale = new THREE.Vector2(1, 1);
      if (!kept.has(normal)) kept.add(normal);
    }
    if (sticker.style === 3 && holoMask && holoSpectrum) {
      // The hologram: the spectrum sheet looked up by the mask's g/b plus
      // the view, as the game does with its first light. The baked colour
      // already carries the wear; the spectrum replaces it where mask.r says.
      kept.add(holoMask);
      kept.add(holoSpectrum);
      material.onBeforeCompile = (shader) => {
        shader.uniforms.uHoloMask = { value: holoMask };
        shader.uniforms.uHoloSpectrum = { value: holoSpectrum };
        shader.uniforms.uKeyDirView = { value: keyDirView };
        shader.fragmentShader = shader.fragmentShader
          .replace('#include <common>', '#include <common>\nuniform sampler2D uHoloMask;\nuniform sampler2D uHoloSpectrum;\nuniform vec3 uKeyDirView;')
          .replace('#include <map_fragment>', `#include <map_fragment>
{
  vec3 fvHoloMask = texture2D(uHoloMask, vMapUv).rgb;
  vec3 vEyeDir = normalize(vViewPosition);
  vec3 vN = normalize(vNormal);
  vec2 fvSpectrumUV = vec2(fvHoloMask.g + dot(vEyeDir, vN) + dot(vEyeDir, uKeyDirView), fvHoloMask.b);
  vec3 fvHoloSpectrumSrc = texture2D(uHoloSpectrum, fvSpectrumUV).rgb;
  // the sRGB curve, as everywhere else in the viewer (was pow 2.2)
  fvHoloSpectrumSrc = mix(fvHoloSpectrumSrc / 12.92, pow((fvHoloSpectrumSrc + 0.055) / 1.055, vec3(2.4)),
                          step(vec3(0.04045), fvHoloSpectrumSrc));
  diffuseColor.rgb = mix(diffuseColor.rgb, fvHoloSpectrumSrc, fvHoloMask.r);
}`);
      };
      material.customProgramCacheKey = () => 'holo';
    }
    disposables.push(material);
    return { material, backing, normal };
  }

  return { bake };
}
