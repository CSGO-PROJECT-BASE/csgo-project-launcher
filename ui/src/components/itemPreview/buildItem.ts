/**
 * One item, built for the viewer: the model, its painted materials, stickers and StatTrak counter.
 * Split out of scene.ts on 19 Dec 2026, which has the whole story.
 */
import * as THREE from 'three';
import { DDSLoader } from 'three/examples/jsm/loaders/DDSLoader.js';

import type {
  ItemPreview, ItemPreviewGlove, ItemPreviewMaterial, ItemPreviewPaint, ItemPreviewSticker,
} from '../../bridge/types';
import { COMPOSITE_FRAGMENT, COMPOSITE_VERTEX_MESH, COMPOSITE_VERTEX_QUAD } from './compositeShaders';
import { PreviewCancelledError, loadMesh, loadTexture, stickerCardGeometry } from './loading';
import type { TextureCache } from './loading';
import { srgbToLinear, textureTransform, tintedPhongPatch } from './paintMaths';
import { createStickerBaker } from './stickerMaterials';
import { GLOVE_FRAGMENT, envmapLuminance, gloveUniforms } from './gloves';

/** What a half-built viewer holds, so a failed or cancelled mount can give it all back. */
/** What building one item's meshes needs from the viewer that shows it. */
export interface ItemBuildContext {
  renderer: THREE.WebGLRenderer;
  disposables: { dispose(): void }[];
  stopIfCancelled: () => void;
  /** The key light's direction in view space, kept current by the viewer; the hologram stickers read it. */
  keyDirView: THREE.Vector3;
}

/** One item, built: the mesh (turned Z-up to Y-up) with its stickers and StatTrak counter as children. */
export interface BuiltItem {
  mesh: THREE.Mesh;
  center: THREE.Vector3;
  size: THREE.Vector3;
  radius: number;
  looseSticker: ItemPreviewSticker | null;
  stickerMeshes: { mesh: THREE.Mesh; sticker: ItemPreviewSticker }[];
  statTrakMesh: THREE.Mesh | null;
  projectedStickers: { sticker: ItemPreviewSticker; material: THREE.Material; order: number }[];
}

/**
 * One item's meshes and materials: the model, every material composited
 * the way the game does it, the stickers and the StatTrak counter. Split out
 * of the turntable viewer (20 Oct 2026) so the Loadout combo can put a
 * weapon and the gloves holding it in one scene. `centre` moves the item
 * to its own centre for the turntable; the combo keeps the launcher's
 * coordinates, which already place the arms on the weapon.
 */
export async function buildItem(ctx: ItemBuildContext, data: ItemPreview, centre = true): Promise<BuiltItem> {
  const { renderer, disposables, stopIfCancelled } = ctx;
  // The composite passes' own shader materials. Kept until every composite
  // has run, so the passes share one compiled program per shader; disposing
  // each straight after its pass made three.js compile the shader again for
  // the next one.
  const bakeMaterials: THREE.Material[] = [];
  const releaseBakeMaterials = () => {
    for (const material of bakeMaterials.splice(0)) material.dispose();
  };
  disposables.push({ dispose: releaseBakeMaterials });

  const loader = new DDSLoader();
  const cache: TextureCache = new Map();

  // -- geometry --
  // A sticker item on its own (12 Oct 2026) has no model: CS:GO only ever
  // showed its flat picture. It is drawn, like CS2 does, on a flat card cut
  // to the art's outline -- the sticker's own material on the front, the
  // paper backing on the back -- built here at the art's shape.
  const looseSticker = data.model === null ? (data.stickers[0] ?? null) : null;
  let geometry: THREE.BufferGeometry;
  const min = new THREE.Vector3();
  const max = new THREE.Vector3();
  if (data.model) {
    geometry = await loadMesh(data.model.url, data.model.vertexCount, data.model.indexCount, data.model.parts);
    disposables.push(geometry);
    stopIfCancelled();
    min.set(...data.model.boundsMin);
    max.set(...data.model.boundsMax);
    // Parts that are never drawn (a glove model's arms) must not frame the
    // view: the bounds are taken over the visible parts only.
    if (data.materials.some((m) => m.hidden)) {
      const position = geometry.getAttribute('position');
      const index = geometry.getIndex();
      if (index) {
        const v = new THREE.Vector3();
        let first = true;
        for (const part of data.model.parts) {
          if (data.materials[part.material]?.hidden) continue;
          for (let i = part.first; i < part.first + part.count; i++) {
            v.fromBufferAttribute(position, index.getX(i));
            if (first) { min.copy(v); max.copy(v); first = false; } else { min.min(v); max.max(v); }
          }
        }
      }
    }
  } else {
    if (!looseSticker) throw new Error('This item has no 3D model.');
    const art = await loadTexture(loader, cache, looseSticker.texture, false);
    stopIfCancelled();
    if (!art) throw new Error("The sticker's picture could not be loaded.");
    const artImage = art.image as { width?: number; height?: number } | undefined;
    const aspect = artImage?.width && artImage?.height ? artImage.width / artImage.height : 1;
    geometry = stickerCardGeometry(aspect);
    disposables.push(geometry);
    geometry.computeBoundingBox();
    if (geometry.boundingBox) {
      min.copy(geometry.boundingBox.min);
      max.copy(geometry.boundingBox.max);
    }
  }
  const center = min.clone().add(max).multiplyScalar(0.5);
  // How far the geometry is moved: to the centre for the turntable, not at
  // all when several items share one space (the Loadout combo).
  const shift = centre ? center.clone() : new THREE.Vector3();
  geometry.translate(-shift.x, -shift.y, -shift.z);
  const size = max.clone().sub(min);
  const radius = Math.max(size.length() / 2, 1);

  // -- materials --
  const paint = data.paint;

  const quadScene = new THREE.Scene();
  const quadCamera = new THREE.OrthographicCamera(-1, 1, 1, -1, 0, 1);
  const quad = new THREE.Mesh(new THREE.PlaneGeometry(2, 2));
  quadScene.add(quad);
  disposables.push(quad.geometry);

  const halfFloat = renderer.extensions.has('EXT_color_buffer_float') || renderer.extensions.has('EXT_color_buffer_half_float');
  const maxSize = Math.min(2048, renderer.capabilities.maxTextureSize);

  // One set of uniforms per composite; both passes share it.
  interface CompositeTextures {
    base: THREE.Texture | null; pattern: THREE.Texture | null; ao: THREE.Texture | null;
    masks: THREE.Texture | null; wearTex: THREE.Texture | null; grunge: THREE.Texture | null;
    exp: THREE.Texture | null;
    pos: THREE.Texture | null;
    surface: THREE.Texture | null;
  }
  interface CompositeParams {
    patternXf: [THREE.Vector4, THREE.Vector4];
    wearXf: [THREE.Vector4, THREE.Vector4];
    grungeXf: [THREE.Vector4, THREE.Vector4];
    baseExponent: number;
    phongBoost: number;
    /** The composite's $phongalbedofactor, as the game computes it. */
    albedoFactor: number;
    /** The drawn material's $phongalbedoboost / $phongalbedotint. */
    albedoBoost: number;
    albedoTint: boolean;
    /** $phongintensity / 255, divided by the VMT's $phongboost where the game does. */
    paintIntensity: number;
  }
  const identityXf = textureTransform(1, 0, 0, 0);
  // The values the skin drawing needs.
  function compositeUniforms(p: ItemPreviewPaint | null, textures: CompositeTextures, params: CompositeParams) {
    return {
      uBase: { value: textures.base }, uHasBase: { value: textures.base !== null },
      uPattern: { value: textures.pattern }, uHasPattern: { value: textures.pattern !== null },
      uAo: { value: textures.ao }, uHasAo: { value: textures.ao !== null },
      uMasks: { value: textures.masks }, uHasMasks: { value: textures.masks !== null },
      uWearTex: { value: textures.wearTex }, uHasWearTex: { value: textures.wearTex !== null },
      uGrunge: { value: textures.grunge }, uHasGrunge: { value: textures.grunge !== null },
      uExp: { value: textures.exp }, uHasExp: { value: textures.exp !== null },
      uPos: { value: textures.pos }, uHasPos: { value: textures.pos !== null },
      uSurface: { value: textures.surface }, uHasSurface: { value: textures.surface !== null },
      uPainted: { value: p !== null },
      uHasGeometry: { value: false },
      uStyle: { value: p?.style ?? 0 },
      uColor0: { value: srgbToLinear(p?.colors[0] ?? [0, 0, 0]) },
      uColor1: { value: srgbToLinear(p?.colors[1] ?? [0, 0, 0]) },
      uColor2: { value: srgbToLinear(p?.colors[2] ?? [0, 0, 0]) },
      uColor3: { value: srgbToLinear(p?.colors[3] ?? [0, 0, 0]) },
      uPatternXf0: { value: params.patternXf[0] }, uPatternXf1: { value: params.patternXf[1] },
      uWearXf0: { value: params.wearXf[0] }, uWearXf1: { value: params.wearXf[1] },
      uGrungeXf0: { value: params.grungeXf[0] }, uGrungeXf1: { value: params.grungeXf[1] },
      uWearAmt: { value: p?.wear ?? 0 },
      uPaintExponent: { value: (p?.phongExponent ?? 16) / 255 },
      uPaintIntensity: { value: params.paintIntensity },
      uPhongAlbedoFactor: { value: params.albedoFactor },
      uAlbedoBoost: { value: params.albedoBoost },
      uAlbedoTint: { value: params.albedoTint },
      uBaseExponent: { value: params.baseExponent },
      uPhongBoost: { value: params.phongBoost },
      uMode: { value: 0 },
      uKeepAlpha: { value: false },
      uScrape: { value: 0 },
      uCenter: { value: shift.clone() },
    };
  }

  const meshScene = new THREE.Scene();
  const hidden = new THREE.MeshBasicMaterial({ visible: false });

  // Runs the composite into `target`: the quad pass, then (for the weapon's
  // own material groups) the mesh pass on top.
  function composite(target: THREE.WebGLRenderTarget, uniforms: ReturnType<typeof compositeUniforms>, mode: number,
                     materialIndex: number | null) {
    const previousTarget = renderer.getRenderTarget();
    uniforms.uMode.value = mode;
    uniforms.uHasGeometry.value = false;
    const quadMaterial = new THREE.ShaderMaterial({
      vertexShader: COMPOSITE_VERTEX_QUAD, fragmentShader: COMPOSITE_FRAGMENT,
      depthTest: false, depthWrite: false, blending: THREE.NoBlending, uniforms,
    });
    quad.material = quadMaterial;
    renderer.setRenderTarget(target);
    renderer.setClearColor(0x000000, 0);
    renderer.clear();
    renderer.render(quadScene, quadCamera);
    bakeMaterials.push(quadMaterial);

    if (materialIndex !== null) {
      const meshMaterial = new THREE.ShaderMaterial({
        vertexShader: COMPOSITE_VERTEX_MESH, fragmentShader: COMPOSITE_FRAGMENT,
        depthTest: false, depthWrite: false, blending: THREE.NoBlending, side: THREE.DoubleSide,
        uniforms: { ...uniforms, uHasGeometry: { value: true }, uMode: { value: mode } },
      });
      const slots = data.materials.map((_, i) => (i === materialIndex ? meshMaterial : hidden));
      const bakeMesh = new THREE.Mesh(geometry, slots);
      bakeMesh.frustumCulled = false;
      meshScene.add(bakeMesh);
      renderer.render(meshScene, quadCamera);
      meshScene.remove(bakeMesh);
      bakeMaterials.push(meshMaterial);
    }
    renderer.setRenderTarget(previousTarget);
  }

  // Draws one quad pass of the glove composite into `target`.
  function gloveQuad(target: THREE.WebGLRenderTarget, uniforms: ReturnType<typeof gloveUniforms>, mode: number) {
    const previousTarget = renderer.getRenderTarget();
    uniforms.uMode.value = mode;
    const quadMaterial = new THREE.ShaderMaterial({
      vertexShader: COMPOSITE_VERTEX_QUAD, fragmentShader: GLOVE_FRAGMENT,
      depthTest: false, depthWrite: false, blending: THREE.NoBlending, uniforms,
    });
    quad.material = quadMaterial;
    renderer.setRenderTarget(target);
    renderer.setClearColor(0x000000, 0);
    renderer.clear();
    renderer.render(quadScene, quadCamera);
    bakeMaterials.push(quadMaterial);
    renderer.setRenderTarget(previousTarget);
  }

  /**
   * A glove's material: the CustomCharacter composite (gloves.ts) run for the
   * base, the normal map and masks1 the way the game runs it for each hand,
   * then folded into the viewer's albedo + surface sheets.
   */
  async function buildGloveMaterial(info: ItemPreviewMaterial, glove: ItemPreviewGlove): Promise<THREE.Material> {
    const tex = glove.textures;
    const volumes = data.volume ?? {};
    const isVolume = (url: string | null | undefined) => !!url && (volumes[url] ?? 1) > 1;
    const [bump, masks1, materialMask, ao, grunge, detail, detailNormal, pattern, noise] = await Promise.all([
      loadTexture(loader, cache, info.normal, true, data.clamp),
      loadTexture(loader, cache, glove.masks1, true, data.clamp),
      loadTexture(loader, cache, tex?.materialMask, false, data.clamp),
      loadTexture(loader, cache, tex?.ao, false, data.clamp),
      loadTexture(loader, cache, tex?.grunge, true, data.clamp, isVolume(tex?.grunge)),
      loadTexture(loader, cache, tex?.detail, true, data.clamp, isVolume(tex?.detail)),
      loadTexture(loader, cache, tex?.detailNormal, true, data.clamp, isVolume(tex?.detailNormal)),
      loadTexture(loader, cache, tex?.pattern, true, data.clamp),
      loadTexture(loader, cache, tex?.noise, true, data.clamp),
    ]);
    stopIfCancelled();
    if (!materialMask) {
      // Without the material mask there is nothing to composite; show the
      // hand's plain base texture.
      const base = await loadTexture(loader, cache, info.base, true, data.clamp);
      const plain = new THREE.MeshStandardMaterial({ map: base ?? undefined, side: THREE.DoubleSide });
      if (base) base.colorSpace = THREE.SRGBColorSpace;
      disposables.push(plain);
      return plain;
    }
    const sliceUrls = new Map<THREE.Texture, string>();
    if (grunge && tex?.grunge) sliceUrls.set(grunge, tex.grunge);
    if (detail && tex?.detail) sliceUrls.set(detail, tex.detail);
    if (detailNormal && tex?.detailNormal) sliceUrls.set(detailNormal, tex.detailNormal);
    const slices = (t: THREE.Texture | null) => {
      const url = t ? sliceUrls.get(t) : undefined;
      return url ? Math.max(1, volumes[url] ?? 1) : 1;
    };

    const maskImage = materialMask.image as { width?: number } | undefined;
    const targetSize = Math.max(256, Math.min(maxSize, maskImage?.width ?? 2048));
    const options: THREE.RenderTargetOptions = {
      type: halfFloat ? THREE.HalfFloatType : THREE.UnsignedByteType,
      generateMipmaps: true,
      minFilter: THREE.LinearMipmapLinearFilter,
      magFilter: THREE.LinearFilter,
      wrapS: THREE.RepeatWrapping,
      wrapT: THREE.RepeatWrapping,
      depthBuffer: false,
    };
    // The three the game composites; kept only as long as they are read.
    const baseTarget = new THREE.WebGLRenderTarget(targetSize, targetSize, options);
    const masksTarget = new THREE.WebGLRenderTarget(targetSize, targetSize, options);
    const normalTarget = new THREE.WebGLRenderTarget(targetSize, targetSize, options);
    const albedoTarget = new THREE.WebGLRenderTarget(targetSize, targetSize, options);
    const surfaceTarget = new THREE.WebGLRenderTarget(targetSize, targetSize, options);
    albedoTarget.texture.anisotropy = 8;
    normalTarget.texture.anisotropy = 8;
    disposables.push(normalTarget, albedoTarget, surfaceTarget);

    const wear = paint?.wear ?? 0;
    const uniforms = gloveUniforms(info, glove, { bump, masks1, materialMask, ao, grunge, detail, detailNormal, pattern, noise },
                                   wear, slices, textureTransform);
    gloveQuad(baseTarget, uniforms, 0);
    gloveQuad(normalTarget, uniforms, 1);
    gloveQuad(masksTarget, uniforms, 2);
    uniforms.uBaseRT.value = baseTarget.texture;
    uniforms.uNormalRT.value = normalTarget.texture;
    uniforms.uMasksRT.value = masksTarget.texture;
    gloveQuad(surfaceTarget, uniforms, 3);
    gloveQuad(albedoTarget, uniforms, 4);
    baseTarget.dispose();
    masksTarget.dispose();

    const material = new THREE.MeshPhysicalMaterial({
      map: albedoTarget.texture,
      normalMap: normalTarget.texture,
      normalScale: new THREE.Vector2(1, 1),
      roughnessMap: surfaceTarget.texture,
      metalnessMap: surfaceTarget.texture,
      specularIntensityMap: surfaceTarget.texture,
      roughness: 1,
      metalness: 1,
      specularIntensity: 1,
      // The room map stands in for the hand's cubemap: as bright as its
      // $envmaptint, and faint for a hand that has none.
      envMapIntensity: glove.envmap ? Math.min(1.5, 0.5 + envmapLuminance(glove) * 2.5) : 0.4,
      side: THREE.DoubleSide,
    });
    material.onBeforeCompile = tintedPhongPatch;
    material.customProgramCacheKey = () => 'cs-tinted-phong';
    disposables.push(material);
    return material;
  }

  async function buildMaterial(info: ItemPreviewMaterial): Promise<THREE.Material> {
    // $alpha 0 (the glove models' "no_arms" slot): never drawn.
    if (info.hidden) return hidden;
    if (data.gloves && info.glove) return buildGloveMaterial(info, info.glove);
    const painted = info.painted && paint !== null;
    const custom = info.custom;
    const triplanar = painted && (paint?.style === 3 || paint?.style === 6);
    const [base, normal, exp, pattern, ao, masks, wearTex, grunge, pos, surface] = await Promise.all([
      loadTexture(loader, cache, info.base, true, data.clamp),
      loadTexture(loader, cache, info.normal, true, data.clamp),
      loadTexture(loader, cache, info.exponent, true, data.clamp),
      painted ? loadTexture(loader, cache, paint?.pattern, true, data.clamp) : null,
      painted ? loadTexture(loader, cache, custom?.ao, true, data.clamp) : null,
      painted ? loadTexture(loader, cache, custom?.masks, true, data.clamp) : null,
      painted ? loadTexture(loader, cache, paint?.wearTexture, true, data.clamp) : null,
      painted ? loadTexture(loader, cache, paint?.grunge, true, data.clamp) : null,
      triplanar ? loadTexture(loader, cache, custom?.pos, false) : null,
      triplanar ? loadTexture(loader, cache, custom?.surface, false) : null,
    ]);
    stopIfCancelled();

    const baseImage = base?.image as { width?: number } | undefined;
    const sizeHint = painted ? (custom?.dim ?? 2048) : (baseImage?.width ?? 1024);
    const targetSize = Math.max(256, Math.min(maxSize, sizeHint));
    const options: THREE.RenderTargetOptions = {
      type: halfFloat ? THREE.HalfFloatType : THREE.UnsignedByteType,
      generateMipmaps: true,
      minFilter: THREE.LinearMipmapLinearFilter,
      magFilter: THREE.LinearFilter,
      wrapS: THREE.RepeatWrapping,
      wrapT: THREE.RepeatWrapping,
      depthBuffer: false,
    };
    const albedoTarget = new THREE.WebGLRenderTarget(targetSize, targetSize, options);
    const surfaceTarget = new THREE.WebGLRenderTarget(targetSize, targetSize, options);
    albedoTarget.texture.anisotropy = 8;
    disposables.push(albedoTarget, surfaceTarget);

    const p: ItemPreviewPaint | null = painted ? paint : null;
    // The game's own scale rule (cs_custom_weapon_visualsdata_processor):
    // spray-paint styles scale by WeaponLength / 36, everything else by the
    // weapon's UVScale, unless the kit ignores weapon size. The scratch and
    // grime sheets take the seed's own 1.6-1.8 scale times the same factor.
    const phongBoost = info.phongBoost && info.phongBoost > 0 ? info.phongBoost : 1;
    // The shine, as CCSWeaponVisualsDataProcessor::GenerateCustomMaterialKeyValues
    // sets it up: the kit's phongalbedoboost (minus one) against the weapon
    // VMT's own $phongalbedoboost (or $phongboost when it has none) gives the
    // composite's $phongalbedofactor, and the material drawn with the result
    // gets the larger of the two as its $phongalbedoboost. The anodized,
    // antiqued and gunsmith styles force $phongalbedotint on; the others keep
    // what the VMT says.
    const origAlbedoBoostRaw = info.phongAlbedoBoost ?? -1;
    const hasAlbedoBoost = origAlbedoBoostRaw !== -1;
    const origAlbedoBoost = hasAlbedoBoost ? origAlbedoBoostRaw : phongBoost;
    let albedoFactor = 1;
    let albedoBoost = origAlbedoBoost;
    let albedoTint = info.phongAlbedoTint ?? false;
    let paintIntensity = 1;
    if (p) {
      const kitAlbedoBoost = p.albedoBoost - 1;
      albedoFactor = kitAlbedoBoost <= 0 ? (origAlbedoBoost > 0 ? origAlbedoBoost : 1) : origAlbedoBoost / kitAlbedoBoost;
      const tintedStyle = [4, 5, 6, 8, 9].includes(p.style);
      if (tintedStyle) {
        albedoBoost = Math.max(origAlbedoBoost, kitAlbedoBoost);
        albedoTint = true;
      }
      paintIntensity = p.phongIntensity / 255;
      if (phongBoost > 0 && ![4, 5, 6, 8].includes(p.style)) paintIntensity /= phongBoost;
    }
    let params: CompositeParams = {
      patternXf: identityXf, wearXf: identityXf, grungeXf: identityXf,
      baseExponent: (info.phongExponent ?? 4) / 255, phongBoost, albedoFactor, albedoBoost, albedoTint, paintIntensity,
    };
    if (p) {
      const weaponLength = custom?.weaponLength && custom.weaponLength > 0 ? custom.weaponLength : 36;
      const uvScale = custom?.uvScale && custom.uvScale > 0 ? custom.uvScale : 1;
      const sizeScale = p.ignoreWeaponSize ? 1 : (triplanar ? weaponLength / 36 : uvScale);
      params = {
        ...params,
        patternXf: textureTransform(p.scale * sizeScale, p.offsetX, p.offsetY, p.rotation),
        wearXf: textureTransform(p.wearScale * sizeScale, p.wearOffsetX, p.wearOffsetY, p.wearRotation),
        grungeXf: textureTransform(p.grungeScale * sizeScale, p.grungeOffsetX, p.grungeOffsetY, p.grungeRotation),
      };
    }

    const uniforms = compositeUniforms(p, { base, pattern, ao, masks, wearTex, grunge, exp, pos, surface }, params);
    composite(albedoTarget, uniforms, 0, null);
    composite(surfaceTarget, uniforms, 1, null);

    const material = new THREE.MeshPhysicalMaterial({
      map: albedoTarget.texture,
      roughnessMap: surfaceTarget.texture,
      metalnessMap: surfaceTarget.texture,
      specularIntensityMap: surfaceTarget.texture,
      roughness: 1,
      metalness: 1,
      specularIntensity: 1,
      // A painted material has no cubemap in the game ($envmaptint [0 0 0]
      // on the composite); a vanilla one reflects at its VMT's tint, 0.25
      // or so. A faint reflection is kept on both for the shape of the
      // highlights, less on paint.
      envMapIntensity: painted ? 0.6 : 1.6,
      // Both faces: a few viewmodels have parts modelled one-sided or with
      // mirrored halves whose winding flips, and culling those showed the
      // far side of the weapon as missing.
      side: THREE.DoubleSide,
    });
    if (normal) {
      material.normalMap = normal;
      material.normalScale = new THREE.Vector2(1, 1);
    }
    material.onBeforeCompile = tintedPhongPatch;
    material.customProgramCacheKey = () => 'cs-tinted-phong';
    disposables.push(material);
    return material;
  }

  const materials = await Promise.all(data.materials.map((info) => buildMaterial(info)));
  stopIfCancelled();
  // Source textures still needed by live materials (normal maps, holo sheets).
  const kept = new Set<THREE.Texture>();
  for (const m of materials) {
    const nm = (m as THREE.MeshStandardMaterial).normalMap;
    if (nm) kept.add(nm);
  }

  // -- stickers --
  // Each is the game's own decal model for its slot, authored in the same
  // space as the weapon, so it takes the weapon's centring and nothing else.
  // Drawn after the weapon, pulled slightly toward the camera so it never
  // fights the surface it lies on.
  // A sticker on its own is drawn on the card itself (the geometry above),
  // unscraped, and its paper backing becomes the card's back.
  // A sticker the player moved (free sticker placement, 20 Oct 2026) comes
  // either on the model the game generated for its spot -- drawn like a slot's
  // decal -- or, when the game has not made one, with a frame to project the
  // art from; those are built once the weapon stands in the scene (below),
  // since the projection works in its world space.
  // Later slots are drawn over earlier ones, as the game stacks them (the
  // last sticker applied on top), rather than by distance to the camera.
  // The material itself is baked by a StickerBaker (21 Oct 2026, split out
  // so the sticker studio can bake one for a sticker added later).
  const stickerMeshes: THREE.Mesh[] = [];
  const stickerSources: ItemPreviewSticker[] = [];
  const projectedStickers: { sticker: ItemPreviewSticker; material: THREE.Material; order: number }[] = [];
  const baker = createStickerBaker(renderer, disposables, ctx.keyDirView, loader, cache, kept);
  let backingMaterial: THREE.Material | null = null;
  let stickerOrder = 0;
  for (const sticker of data.stickers ?? []) {
    stopIfCancelled();
    try {
      const projected = sticker.url === null && !!sticker.frame;
      const onCard = sticker.url === null && !projected;
      const ownMesh = sticker.url !== null;
      const [stickerGeometry, baked] = await Promise.all([
        sticker.url ? loadMesh(sticker.url, sticker.vertexCount, sticker.indexCount, []) : Promise.resolve(geometry),
        baker.bake(sticker, onCard),
      ]);
      if (ownMesh) disposables.push(stickerGeometry);
      if (!baked) {
        if (onCard) throw new Error("The sticker's picture could not be loaded.");
        continue;
      }
      // (the card was centred with the rest of the geometry above)
      if (ownMesh) stickerGeometry.translate(-shift.x, -shift.y, -shift.z);
      if (baked.normal && ownMesh) stickerGeometry.computeTangents?.();
      if (baked.backing) backingMaterial = baked.backing;
      const material = baked.material;
      const order = 1 + stickerOrder++;
      if (projected && sticker.frame) {
        projectedStickers.push({ sticker, material, order });
        continue;
      }
      const stickerMesh = new THREE.Mesh(stickerGeometry, material);
      stickerMesh.renderOrder = order;
      stickerMeshes.push(stickerMesh);
      stickerSources.push(sticker);
    } catch (error) {
      // A sticker that will not load is left off; the weapon still shows.
      // A sticker on its own is all there is to show, so that is an error.
      if (looseSticker || error instanceof PreviewCancelledError) throw error;
    }
  }

  // -- StatTrak counter --
  // The game's own counter model, which the launcher has already placed on
  // the weapon's StatTrak bone (the way the game bone-merges it), so like a
  // sticker it takes the weapon's centring and nothing else. The body is an
  // ordinary unpainted material; each digit mesh already wears the frame of
  // its sheet that shows its place of the kill count.
  let statTrakMesh: THREE.Mesh | null = null;
  const statTrak = data.statTrak;
  if (statTrak) {
    stopIfCancelled();
    try {
      const counterGeometry = await loadMesh(statTrak.url, statTrak.vertexCount, statTrak.indexCount, statTrak.parts);
      disposables.push(counterGeometry);
      counterGeometry.translate(-shift.x, -shift.y, -shift.z);
      const counterMaterials = await Promise.all(
        statTrak.materials.map(async (info): Promise<THREE.Material> => {
          if (info.hidden) return hidden;
          if (!info.digit) return buildMaterial(info);
          const [digitSheet, digitNormal] = await Promise.all([
            loadTexture(loader, cache, info.base, true, data.clamp),
            loadTexture(loader, cache, info.normal, true, data.clamp),
          ]);
          if (!digitSheet) return hidden;
          digitSheet.colorSpace = THREE.SRGBColorSpace;
          kept.add(digitSheet);
          if (digitNormal) kept.add(digitNormal);
          const tint = info.tint ?? [1, 1, 1];
          const shared = {
            map: digitSheet,
            color: new THREE.Color(tint[0], tint[1], tint[2]),
            side: THREE.DoubleSide,
            alphaTest: info.alphaTest ? 0.5 : 0,
            // The digits sit just above the counter's face; pulled toward
            // the camera so they never fight it.
            polygonOffset: true,
            polygonOffsetFactor: -1,
            polygonOffsetUnits: -2,
          };
          // The gun counter's digits are UnlitGeneric in the game: they glow
          // and take no light. The knife's cut digits are lit like the blade.
          const material = info.unlit
            ? new THREE.MeshBasicMaterial({ ...shared, toneMapped: false })
            : new THREE.MeshStandardMaterial({ ...shared, normalMap: digitNormal ?? undefined, roughness: 0.45, metalness: 0.3 });
          disposables.push(material);
          return material;
        }),
      );
      statTrakMesh = new THREE.Mesh(counterGeometry, counterMaterials);
      statTrakMesh.castShadow = true;
      statTrakMesh.receiveShadow = true;
      statTrakMesh.renderOrder = 1;
    } catch (error) {
      if (error instanceof PreviewCancelledError) throw error;
      // A counter that will not load is left off; the weapon still shows.
    }
  }
  stopIfCancelled();
  // Composites are done; their shader materials go, and the source textures
  // are no longer needed except for the ones live materials keep.
  releaseBakeMaterials();
  for (const pending of cache.values()) {
    const texture = await pending;
    if (texture && !kept.has(texture)) texture.dispose();
    else if (texture) disposables.push(texture);
  }

  const mesh = new THREE.Mesh(
    geometry,
    backingMaterial ?? (materials.length > 0 ? materials : new THREE.MeshStandardMaterial()),
  );
  // A flat card has nothing to throw a shadow on but itself. (The icon rig
  // keys a card from above and in front, so its face is lit as it turns.)
  mesh.castShadow = !looseSticker;
  mesh.receiveShadow = !looseSticker;
  // Source is Z-up; three.js is Y-up. A rotation, not a mirror, so the
  // counter-clockwise winding the launcher wrote stays front-facing.
  mesh.rotation.x = -Math.PI / 2;
  for (const stickerMesh of stickerMeshes) mesh.add(stickerMesh);
  if (statTrakMesh) mesh.add(statTrakMesh);
  disposables.push(hidden);
  return {
    mesh, center, size, radius, looseSticker,
    stickerMeshes: stickerMeshes.map((stickerMesh, index) => ({ mesh: stickerMesh, sticker: stickerSources[index]! })),
    statTrakMesh, projectedStickers,
  };
}
