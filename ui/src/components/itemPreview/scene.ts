/**
 * The three.js side of the 3D item preview. Loaded with import() from
 * ItemPreview3D.tsx, so three.js is its own chunk and costs nothing until the
 * first time somebody opens a preview.
 *
 * What it draws comes entirely from `items/preview`: a mesh the launcher
 * extracted from the game's .mdl/.vvd/.vtx, DDS textures converted from the
 * game's VTFs, and the paint kit's numbers from items_game.txt.
 *
 * HOW A SKIN IS PAINTED
 * ---------------------
 * CS:GO does not ship painted textures. It composites one per item at run
 * time from the weapon's own maps (base texture, ambient occlusion, masks,
 * curvature) and the kit's pattern, colours, seed placement and wear. This
 * file does the same, once per material, into an off-screen texture that the
 * model then wears:
 *
 *   composite(...) -> albedo render target  -> MeshStandardMaterial.map
 *                  -> surface render target -> .roughnessMap / .metalnessMap
 *
 * The per-style maths below is a port of Valve's CustomWeapon compositing
 * shader (the Source 2013 / CS:GO source), including the texture-transform
 * quirk that decides where a seed's pattern lands. What a PBR renderer makes
 * of the result is the viewer's own: see tintedPhongPatch and
 * docs/ITEM_PREVIEW_3D.md. Gloves go through the CustomCharacter port in
 * gloves.ts instead.
 */
import * as THREE from 'three';
import { patternedCharmMaterial } from './charmPatterns';
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js';
import { DDSLoader } from 'three/examples/jsm/loaders/DDSLoader.js';
import { RoomEnvironment } from 'three/examples/jsm/environments/RoomEnvironment.js';

import type {
  ItemPreview, ItemPreviewSticker, ItemPreviewStickerFrame, StickerPlacement,
} from '../../bridge/types';
import { buildItem } from './buildItem';
import { charmParts, loadCs2Charm } from './charms';
import type { Cs2CharmPart } from './charms';
import { DEFAULT_ICON_LIGHTS, buildIconLightRig } from './iconLights';
import type { IconRigFrame } from './iconLights';
import { PreviewCancelledError, PreviewUnsupportedError, loadMesh } from './loading';
import type { TextureCache } from './loading';
import { createStickerBaker, projectSticker } from './stickerMaterials';
import type { StickerBake } from './stickerMaterials';
import { placeStickerFrame, sameFrame, surfaceProbe } from './stickerPlacement';
import type { StickerFrame } from './stickerPlacement';
import type { StudioHandle } from './studioHandle';

export { PreviewCancelledError, PreviewUnsupportedError } from './loading';
export { projectSticker } from './stickerMaterials';
export { STICKER_PLACEMENT_RANGE, placeStickerFrame, surfaceProbe } from './stickerPlacement';
export type { StickerFrame, SurfaceProbe } from './stickerPlacement';
export type { StudioCharm, StudioExact, StudioHandle } from './studioHandle';
export { loadCs2Charm } from './charms';
export { buildItem } from './buildItem';
export type { BuiltItem, ItemBuildContext } from './buildItem';

/**
 * The viewer's tone mapping (THREE.CustomToneMapping). Three stages:
 *  1. exposure;
 *  2. a lift of the dark end -- the colour is scaled so its luminance goes
 *     as lum^0.8 (hue and saturation kept, which a per-channel power would
 *     not): 0.02 becomes 0.044, 0.25 becomes 0.33, 0.9 becomes 0.92. This
 *     is what makes a dark finish read as the item pictures do (the
 *     pictures the launcher shows are the Steam ones, CS2's soft studio
 *     renders, which lift shadows) without a global gain that would blow a
 *     bright skin's lit side to flat white -- that was the problem with
 *     exposure 2.5 on 20 Oct 2026: a Whiteout turned into a silhouette;
 *  3. linear up to a knee, then an exponential shoulder to white in place
 *     of a hard clip, continuous in value and slope at the knee, so what
 *     does run bright keeps its shading.
 * Below the knee nothing is crushed: the Neutral mapper used before mapped
 * x to 6.25x^2 under 0.08 (a product-shot curve with a camera black level)
 * and turned every dark finish black whatever the lights did.
 */
const sourceToneMapping = /* glsl */ `
vec3 CustomToneMapping( vec3 color ) {
	color = max( color * toneMappingExposure, vec3( 0.0 ) );
	float lum = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	if ( lum > 1e-5 ) color *= pow( lum, 0.8 ) / lum;
	const float knee = 0.7;
	vec3 over = max( color - knee, vec3( 0.0 ) );
	return min( color, vec3( knee ) ) + ( 1.0 - knee ) * ( 1.0 - exp( -over / ( 1.0 - knee ) ) );
}`;
THREE.ShaderChunk.tonemapping_pars_fragment = THREE.ShaderChunk.tonemapping_pars_fragment.replace(
  'vec3 CustomToneMapping( vec3 color ) { return color; }',
  sourceToneMapping,
);

/** Where the camera stands: what it looks at, and from where about it. */
interface Standpoint {
  target: THREE.Vector3;
  offset: THREE.Vector3;
}

export interface PreviewHandle {
  resetView(): void;
  dispose(): void;
  /**
   * The sticker studio's controls (21 Oct 2026), when the item can take
   * stickers in the launcher: a gun with `stickerFrames` from the launcher.
   * Null for knives, gloves, a sticker on its own and older launchers.
   */
  studio: StudioHandle | null;
}

/** Quick capability check, before anything is downloaded or converted. */
export function webglSupported(): boolean {
  try {
    const canvas = document.createElement('canvas');
    const gl = canvas.getContext('webgl2');
    if (!gl) return false;
    const ok = gl.getExtension('WEBGL_compressed_texture_s3tc') !== null;
    gl.getExtension('WEBGL_lose_context')?.loseContext();
    return ok;
  } catch {
    return false;
  }
}

// -- the viewer ------------------------------------------------------------

interface MountState {
  renderer: THREE.WebGLRenderer | null;
  controls: { dispose(): void } | null;
  disposables: { dispose(): void }[];
  /** Set once the mount has been torn down; work still in flight stops at its next step. */
  dead: boolean;
}

/**
 * Builds the viewer in `host`. `isCancelled` is asked between steps: when the
 * window was closed (or switched to another item) while this one was still
 * loading, the rest of the work is skipped and PreviewCancelledError thrown.
 *
 * A mount that fails or is cancelled part-way frees its WebGL context and
 * everything it made; before, those stayed alive until the garbage collector
 * got round to them.
 */
export async function mountPreview(host: HTMLElement, data: ItemPreview, isCancelled?: () => boolean): Promise<PreviewHandle> {
  const state: MountState = { renderer: null, controls: null, disposables: [], dead: false };
  try {
    return await buildPreview(host, data, state, () => state.dead || isCancelled?.() === true);
  } catch (error) {
    state.dead = true;
    try {
      state.controls?.dispose();
      for (const item of state.disposables) item.dispose();
      if (state.renderer) {
        state.renderer.dispose();
        state.renderer.forceContextLoss();
        state.renderer.domElement.remove();
      }
    } catch {
      // Best effort: the original error is the one worth reporting.
    }
    throw error;
  }
}

// Builds the 3D view of an item: model, light, camera and materials.
async function buildPreview(host: HTMLElement, data: ItemPreview, state: MountState, cancelled: () => boolean): Promise<PreviewHandle> {
  const stopIfCancelled = () => {
    if (cancelled()) throw new PreviewCancelledError('the preview was closed');
  };
  const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true, powerPreference: 'high-performance' });
  state.renderer = renderer;
  const loaderUnpacksDxt = (DDSLoader as unknown as { unpacksDxtWhenNeeded?: boolean }).unpacksDxtWhenNeeded === true;
  if (!loaderUnpacksDxt && !renderer.extensions.has('WEBGL_compressed_texture_s3tc')) {
    throw new PreviewUnsupportedError('S3TC textures are not supported');
  }
  renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
  renderer.shadowMap.enabled = true;
  // The light and the model never move (only the camera orbits), so the
  // shadow map is drawn once, with the first frame, not again every frame.
  renderer.shadowMap.autoUpdate = false;
  renderer.shadowMap.needsUpdate = true;
  renderer.shadowMap.type = THREE.PCFShadowMap;
  renderer.outputColorSpace = THREE.SRGBColorSpace;
  // The game's icon renderer does no tone mapping: linear light, clipped at
  // white. Neutral (Khronos PBR Neutral) was used here before and is built
  // for product shots with a camera's black level: below 0.08 it maps x to
  // 6.25x^2, so a dark finish -- the 32/255 frame of a Candy Apple, 0.017
  // linear once lit -- came out at 0.002, pitch black, whatever the lights
  // did. The viewer now maps linearly like the game and only rolls off
  // above a knee (sourceToneMapping) so a bright skin's lit side keeps its
  // shading instead of clipping flat.
  //
  // Exposure 1: the game's own light levels, with the curve's dark lift
  // (sourceToneMapping) doing what the item pictures do. Headless renders
  // of this very code (20 Oct 2026) put a Candy Apple's frame at 63/255 and
  // its slide at 172 against 61 and 212 in the item picture, and a
  // Whiteout's lit side at 240-odd with its shading intact. Exposure alone
  // could not do both: 2.5 matched the dark frame and turned the Whiteout
  // into a flat white silhouette ("washes out everything"), and 1.2 with
  // the lift still read too bright.
  renderer.toneMapping = THREE.CustomToneMapping;
  renderer.toneMappingExposure = 1.0;
  renderer.setClearColor(0x000000, 0);
  host.appendChild(renderer.domElement);

  const disposables = state.disposables;

  const scene = new THREE.Scene();
  const pmrem = new THREE.PMREMGenerator(renderer);
  const room = new RoomEnvironment();
  const envMap = pmrem.fromScene(room, 0.04).texture;
  scene.environment = envMap;
  // The room map is kept only for the shape of its reflections, dim: a
  // composited weapon has no cubemap in the game ($envmaptint is zeroed on
  // it), a vanilla one reflects at its VMT's tint. The light itself is the
  // game's own icon rig, built once the model's centre is known (below).
  // (0.15 here, under the lift above, is about the 0.25 it was without.)
  scene.environmentIntensity = 0.15;
  room.dispose();
  disposables.push(pmrem, envMap);

  // Source lights everything with an ambient cube as well: the icon
  // renderer's is 0.15 on all six faces (CRenderToRTHelper::Init). Without
  // a floor like it the side facing away from every light goes to nothing.
  scene.add(new THREE.AmbientLight(0xffffff, 0.15 * Math.PI));

  const camera = new THREE.PerspectiveCamera(30, 1, 0.1, 2000);
  const controls = new OrbitControls(camera, renderer.domElement);
  state.controls = controls;
  controls.enableDamping = true;
  controls.dampingFactor = 0.08;
  controls.autoRotate = true;
  controls.autoRotateSpeed = 1.2;
  // The turntable stops for good the moment the player takes hold.
  controls.addEventListener('start', () => {
    controls.autoRotate = false;
  });

  const keyDirView = new THREE.Vector3();
  const item = await buildItem({ renderer, disposables, stopIfCancelled, keyDirView }, data, true);
  const { mesh, center, size, radius, looseSticker, projectedStickers } = item;

  // -- lights --
  // The game's icon rig for this weapon, standing in the model's own frame
  // (it joins the model's pivot below, so it turns with the model and is
  // mirrored to the camera's side in the loop).
  const modelFile = (data.model?.path ?? '').toLowerCase().split('/').pop() ?? '';
  const rigFrame: IconRigFrame = !data.model || data.gloves ? 'frontal' : modelFile.startsWith('v_') ? 'viewmodel' : 'worldmodel';
  const lightRig = buildIconLightRig(
    data.lights && data.lights.length > 0 ? data.lights : DEFAULT_ICON_LIGHTS,
    rigFrame,
    radius,
  );
  const rig = lightRig.rig;
  const key = lightRig.key;
  if (key) {
    // The key casts the weapon's own shadows (the barrel on the receiver,
    // the scope on the body). Its frustum is narrowed from the spot's wide
    // cone to just the model (shadow.focus scales the shadow camera's field
    // of view), or a 2048 map would spend a few dozen texels on the weapon;
    // near and far bracket the model.
    key.castShadow = true;
    key.shadow.mapSize.set(2048, 2048);
    key.shadow.bias = -0.0005;
    key.shadow.normalBias = radius * 0.004;
    key.shadow.radius = 3;
    key.shadow.focus = Math.min(1, Math.atan((radius * 1.3) / Math.max(1, lightRig.shadowDistance)) / Math.max(0.01, key.angle));
    const shadowCamera = key.shadow.camera as THREE.PerspectiveCamera;
    shadowCamera.near = Math.max(0.1, lightRig.shadowDistance - radius * 2.5);
    shadowCamera.far = lightRig.shadowDistance + radius * 2.5;
    shadowCamera.updateProjectionMatrix();
  }

  // A model that is longest along Source Z (a knife's world model stands on
  // its pommel, blade up) is laid down, blade to the right, so it frames and
  // reads like a weapon rather than a pole.
  // (a sticker card stands upright on purpose: it is shown face-on)
  const standing = !looseSticker && size.z > Math.max(size.x, size.y);
  const pivot = new THREE.Group();
  pivot.add(mesh);
  // The game's lights stand in the model's frame: they turn with it.
  pivot.add(rig);
  // A model with its own icon camera (knife world models, the glove icon
  // models): the whole model is turned so that camera's view is straight
  // down -Z with its up along +Y, which lets the orbit controls (and the
  // turntable) work in their own frame while the first view is the game's
  // own icon shot. Source (x, y, z) -> three (x, z, -y).
  const toThree = (v: [number, number, number]) => new THREE.Vector3(v[0], v[2], -v[1]);
  const iconCamera = data.model?.inventoryCamera;
  let iconTarget: THREE.Vector3 | null = null;
  // Without one, a standing model is laid down, blade to the right and
  // lifted a little, roughly the way the icons pose a knife.
  if (standing && !iconCamera) pivot.rotation.z = -Math.PI / 2 + THREE.MathUtils.degToRad(22);
  if (iconCamera) {
    const forward = toThree(iconCamera.forward).normalize();
    const up = toThree(iconCamera.up);
    up.sub(forward.clone().multiplyScalar(up.dot(forward))).normalize();
    const right = new THREE.Vector3().crossVectors(forward, up).normalize();
    // Camera basis (right, up, back) as columns; the pivot takes its inverse.
    const basis = new THREE.Matrix4().makeBasis(right, up, forward.clone().negate());
    pivot.quaternion.setFromRotationMatrix(basis.clone().transpose());
    // The icon frames the hands off-centre; the viewer looks the same way
    // but at the model's centre, which orbits better.
    iconTarget = new THREE.Vector3();
  }
  // A sticker card: the first view is straight at its face, the way the
  // icon shot is taken, and the turntable then shows the back.
  if (looseSticker) iconTarget = new THREE.Vector3();
  scene.add(pivot);

  // Placed stickers without a generated model: projected onto the weapon
  // where it now stands. The decal is built in world space, so it is added
  // to the scene beside the pivot, not under the mesh.
  // The stickers already on the gun, by slot, whichever way they were drawn
  // (the sticker studio hides one while it is marked to be scraped off).
  const existingBySlot = new Map<number, THREE.Object3D[]>();
  for (const { mesh: stickerMesh, sticker } of item.stickerMeshes) {
    existingBySlot.set(sticker.slot, [...(existingBySlot.get(sticker.slot) ?? []), stickerMesh]);
  }
  if (projectedStickers.length > 0) {
    pivot.updateMatrixWorld(true);
    for (const { sticker, material, order } of projectedStickers) {
      if (!sticker.frame) continue;
      const decal = projectSticker(mesh, sticker.frame, center);
      if (!decal) continue;
      disposables.push(decal);
      const decalMesh = new THREE.Mesh(decal, material);
      decalMesh.renderOrder = order;
      scene.add(decalMesh);
      existingBySlot.set(sticker.slot, [...(existingBySlot.get(sticker.slot) ?? []), decalMesh]);
    }
  }

  // -- framing --
  // A frame is drawn only when the picture would change: the camera moved
  // (turntable, drag, the damping after a drag) or the view was resized or
  // reset. A weapon left sitting still costs the GPU nothing.
  let needsRender = true;
  // How a frame is drawn, and what is told of it: the studio steps in for both.
  let draw = () => renderer.render(scene, camera);
  let drawn: (() => void) | null = null;
  // The studio's own views (20 Dec 2026): the whole gun filling the space, or
  // close to one sticker. `flight` is the way there; `fitted` keeps the whole
  // gun filling the space when the window changes, until the player turns it.
  let flight: { from: Standpoint; to: Standpoint; began: number } | null = null;
  let fitted = false;

  // -- the sticker studio --
  // The player's own stickers, placed on this gun from the slots' frames the
  // launcher sent, each projected onto the gun as a placed sticker is and
  // re-projected as it is dragged. Built lazily by the handle below; a plain
  // inspect never pays for it.
  const studioFrames = (data.stickerFrames ?? []).filter((frame) => frame.slot >= 0 && frame.slot < 10);
  const studio: StudioHandle | null = studioFrames.length > 0 && !looseSticker && !data.gloves
    ? (() => {
        interface StudioSticker {
          bake: StickerBake;
          /** The sticker's own material, for a bake with the exact model's shading. */
          material: ItemPreviewSticker;
          placement: StickerPlacement;
          frame: StickerFrame;
          mesh: THREE.Mesh | null;
          /** The game's model for the spot (setExact), drawn instead of `mesh`. */
          exact: THREE.Mesh | null;
          /** The game shows nothing where it sits (setExact). */
          offGun: boolean;
          /** Bumped whenever the exact model is dropped, so a late one is not put back. */
          exactToken: number;
          /** Placed from its own slot's frame rather than slot 0's (setSticker's onSlot). */
          onSlot: boolean;
          /** Its frame on the gun: the box, and a cross through the centre for lining up. */
          outline: THREE.LineSegments;
        }
        const placed = new Map<number, StudioSticker>();
        const frameOfSlot = new Map<number, ItemPreviewStickerFrame>();
        for (const frame of studioFrames) frameOfSlot.set(frame.slot, frame);
        // Every studio sticker is placed from ONE frame, slot 0's, whatever
        // slot it will go in: the same turn and size then look the same on
        // every sticker, and they all start from the same spot. The game
        // keeps a placement relative to the sticker's own slot, so Make
        // craft converts (slotPlacement below); for slot 0 and the slots
        // that borrow its frame (csgo_gc's added ones) that is the identity.
        const baseFrame: ItemPreviewStickerFrame = frameOfSlot.get(0) ?? studioFrames[0]!;
        // Standard spots (11 Dec 2026): a sticker placed from its own slot's
        // frame. Left at the start it is drawn on the slot's frame exactly as
        // the game sends it -- what the game shows for a sticker applied the
        // normal way -- not settled onto the surface the way a moved one is.
        const atStart = (p: StickerPlacement) =>
          Math.abs(p.across) < 1e-4 && Math.abs(p.up) < 1e-4 && Math.abs(p.rotate) < 1e-4 && Math.abs(p.size - 1) < 1e-4;
        const fromFrame = (slot: number, onSlot: boolean): ItemPreviewStickerFrame =>
          (onSlot ? frameOfSlot.get(slot) : undefined) ?? baseFrame;
        const studioFrame = (slot: number, onSlot: boolean, placement: StickerPlacement): StickerFrame => {
          const frame = fromFrame(slot, onSlot);
          if (onSlot && atStart(placement)) {
            return { centre: [...frame.centre], out: [...frame.out], up: [...frame.up], across: [...frame.across], half: frame.half };
          }
          return placeStickerFrame(frame, placement, probe);
        };
        const probe = surfaceProbe(mesh.geometry, center);
        // The bakes come from the studio's own baker: its textures are freed
        // with the viewer, which is when the studio is done with them.
        const studioLoader = new DDSLoader();
        const studioCache: TextureCache = new Map();
        const studioKept = new Set<THREE.Texture>();
        disposables.push({
          dispose() {
            for (const pending of studioCache.values()) void pending.then((texture) => texture?.dispose());
          },
        });
        const studioBaker = createStickerBaker(renderer, disposables, keyDirView, studioLoader, studioCache, studioKept);
        // One bake per kit: a sticker put down, taken off and put down again
        // is not composited twice.
        const bakes = new Map<number, Promise<StickerBake | null>>();
        // ... and one per kit and shading sheet, for the exact models
        const aoBakes = new Map<string, Promise<StickerBake | null>>();
        const raycaster = new THREE.Raycaster();
        const pointer = new THREE.Vector2();
        let selected: number | null = null;
        // The charm or sticker slab (setCharm): its parts, carried by the gun's mesh.
        let charmGroup: THREE.Group | null = null;
        let charmToken = 0;
        const charmMetal = new THREE.MeshStandardMaterial({ color: 0xd9dadd, metalness: 0.75, roughness: 0.28 });
        const charmTag = new THREE.MeshStandardMaterial({ color: 0xc4c8cd, metalness: 0.7, roughness: 0.35 });
        const charmGlass = new THREE.MeshPhysicalMaterial({
          color: 0xe8f1fb, metalness: 0, roughness: 0.04, transparent: true, opacity: 0.2, depthWrite: false,
          clearcoat: 1, clearcoatRoughness: 0.05,
        });
        disposables.push(charmMetal, charmTag, charmGlass);
        disposables.push({
          dispose() {
            charmGroup?.traverse((child) => {
              if (child instanceof THREE.Mesh && !child.userData.shared) child.geometry.dispose();
            });
          },
        });

        // Each sticker's frame drawn on the gun, just off the surface: the
        // selected one always, in launcher blue and twice over so it stands
        // out from the rest; the others too, faint, while outlines
        // are on -- for lining stickers up with each other and the gun.
        let outlinesOn = false;
        const selectedLine = new THREE.LineBasicMaterial({ color: 0x5b8dff, transparent: true, opacity: 1, depthTest: false });
        const otherLine = new THREE.LineBasicMaterial({ color: 0xe8f1ff, transparent: true, opacity: 0.5, depthTest: false });
        // a sticker the game would show nowhere: always outlined, in red
        const offGunLine = new THREE.LineBasicMaterial({ color: 0xff5a5a, transparent: true, opacity: 0.95, depthTest: false });
        // the free standard spots (setSpotMarkers): faint blue boxes
        const spotLine = new THREE.LineBasicMaterial({ color: 0x9db4dd, transparent: true, opacity: 0.55, depthTest: false });
        const spotMarkers = new Map<number, THREE.LineSegments>();
        disposables.push(selectedLine, otherLine, offGunLine, spotLine);
        disposables.push({
          dispose() {
            for (const entry of placed.values()) entry.exact?.geometry.dispose();
          },
        });
        const newOutline = () => {
          const geometry = new THREE.BufferGeometry();
          // four edges and the centre cross: six segments
          geometry.setAttribute('position', new THREE.Float32BufferAttribute(new Float32Array(12 * 3), 3));
          const line = new THREE.LineSegments(geometry, otherLine);
          line.renderOrder = 100;
          line.visible = false;
          line.frustumCulled = false;
          scene.add(line);
          return line;
        };
        // The second, slightly larger box about the selected sticker.
        const selectedBox = newOutline();
        selectedBox.material = selectedLine;
        disposables.push(selectedBox.geometry);

        // -- before and after (20 Dec 2026) --
        let before = false;
        draw = () => {
          if (!before) {
            renderer.render(scene, camera);
            return;
          }
          const hidden: THREE.Object3D[] = [...spotMarkers.values(), selectedBox];
          for (const entry of placed.values()) {
            hidden.push(entry.outline);
            if (entry.mesh) hidden.push(entry.mesh);
            if (entry.exact) hidden.push(entry.exact);
          }
          const fixed = [...existingBySlot.values()].flat();
          const was = [...hidden, ...fixed].map((object) => ({ object, visible: object.visible }));
          for (const object of hidden) object.visible = false;
          for (const object of fixed) object.visible = true;
          renderer.render(scene, camera);
          for (const { object, visible } of was) object.visible = visible;
        };
        /** The middle of a sticker already on the gun, in the model's own space. */
        const fixedCentre = (slot: number): THREE.Vector3 | null => {
          const object = existingBySlot.get(slot)?.[0];
          if (!object) return null;
          const middle = new THREE.Box3().setFromObject(object).getCenter(new THREE.Vector3());
          return mesh.worldToLocal(middle).add(center);
        };
        /** Where a sticker already on the gun sits: its own frame when it was moved, else its slot's, about its real middle. */
        const fixedFrame = (slot: number): StickerFrame | null => {
          const middle = fixedCentre(slot);
          const sticker = (data.stickers ?? []).find((one) => one.slot === slot);
          const own = sticker?.frame ?? frameOfSlot.get(slot);
          if (!middle || !own) return null;
          return {
            centre: [middle.x, middle.y, middle.z], out: [...own.out], up: [...own.up], across: [...own.across], half: own.half,
          };
        };
        const frameAt = (slot: number, what: 'new' | 'fixed' | 'spot'): StickerFrame | null =>
          what === 'new' ? placed.get(slot)?.frame ?? null : what === 'fixed' ? fixedFrame(slot) : frameOfSlot.get(slot) ?? null;
        const behind = (frame: StickerFrame) =>
          new THREE.Vector3(...frame.out).dot(new THREE.Vector3(...baseFrame.out)) < 0;
        // The wireframe helper: the gun's own edges, faint, over the finish.
        let grid: THREE.LineSegments | null = null;

        const aim = (clientX: number, clientY: number) => {
          const rect = renderer.domElement.getBoundingClientRect();
          pointer.set(((clientX - rect.left) / Math.max(1, rect.width)) * 2 - 1, -((clientY - rect.top) / Math.max(1, rect.height)) * 2 + 1);
          raycaster.setFromCamera(pointer, camera);
        };
        const toWorld = (v: [number, number, number]) => mesh.localToWorld(new THREE.Vector3(v[0] - center.x, v[1] - center.y, v[2] - center.z));
        const toWorldDir = (v: [number, number, number]) => new THREE.Vector3(v[0], v[1], v[2]).transformDirection(mesh.matrixWorld);

        function shapeOutline(entry: StudioSticker) {
          shapeLines(entry.outline, entry.frame);
        }
        function shapeLines(line: THREE.LineSegments, f: StickerFrame) {
          mesh.updateMatrixWorld(true);
          const c = toWorld(f.centre).add(toWorldDir(f.out).multiplyScalar(Math.max(0.02, f.half * 0.04)));
          const a = toWorldDir(f.across).multiplyScalar(f.half);
          const u = toWorldDir(f.up).multiplyScalar(f.half);
          const corners = [c.clone().sub(a).sub(u), c.clone().add(a).sub(u), c.clone().add(a).add(u), c.clone().sub(a).add(u)];
          const attribute = line.geometry.getAttribute('position') as THREE.BufferAttribute;
          for (let i = 0; i < 4; i++) {
            const from = corners[i]!, to = corners[(i + 1) % 4]!;
            attribute.setXYZ(i * 2, from.x, from.y, from.z);
            attribute.setXYZ(i * 2 + 1, to.x, to.y, to.z);
          }
          // the centre cross, a fifth of the box each way
          const ca = a.clone().multiplyScalar(0.2), cu = u.clone().multiplyScalar(0.2);
          const cross = [c.clone().sub(ca), c.clone().add(ca), c.clone().sub(cu), c.clone().add(cu)];
          cross.forEach((p, i) => attribute.setXYZ(8 + i, p.x, p.y, p.z));
          attribute.needsUpdate = true;
        }
        function drawOutline() {
          for (const [slot, entry] of placed) {
            const isSelected = slot === selected;
            entry.outline.material = entry.offGun ? offGunLine : isSelected ? selectedLine : otherLine;
            entry.outline.visible = isSelected || outlinesOn || entry.offGun;
          }
          const chosen = selected === null ? undefined : placed.get(selected);
          // One already on the gun lights up too when it is chosen (20 Dec 2026).
          const box = chosen ? chosen.frame : selected === null ? null : fixedFrame(selected);
          selectedBox.visible = box !== null && !chosen?.offGun;
          if (box) shapeLines(selectedBox, { ...box, half: box.half * 1.06 });
          needsRender = true;
        }

        // The exact model gone again (the sticker moved, or was taken off):
        // the projection shows until the page asks for the new spot's.
        function dropExact(entry: StudioSticker) {
          entry.exactToken++;
          if (entry.exact) {
            entry.exact.parent?.remove(entry.exact);
            entry.exact.geometry.dispose();
            entry.exact = null;
          }
          entry.offGun = false;
          if (entry.mesh) entry.mesh.visible = true;
          needsRender = true;
        }

        function project(slot: number, entry: StudioSticker) {
          if (entry.mesh) {
            scene.remove(entry.mesh);
            entry.mesh.geometry.dispose();
            entry.mesh = null;
          }
          pivot.updateMatrixWorld(true);
          const decal = projectSticker(mesh, entry.frame, center);
          if (decal) {
            const decalMesh = new THREE.Mesh(decal, entry.bake.material);
            // Later slots over earlier ones, over the stickers already on the gun.
            decalMesh.renderOrder = 20 + slot;
            scene.add(decalMesh);
            entry.mesh = decalMesh;
          }
          needsRender = true;
        }

        const handle: StudioHandle = {
          frames: studioFrames,
          canvas: renderer.domElement,
          async setSticker(slot, material, placement, onSlot = false) {
            if (!frameOfSlot.has(slot)) return false;
            let pending = bakes.get(material.kit);
            if (!pending) {
              pending = studioBaker.bake(material, false, true);
              bakes.set(material.kit, pending);
            }
            const bake = await pending;
            if (!bake || state.dead) return false;
            handle.removeSticker(slot);
            const entry: StudioSticker = {
              bake, material, placement: { ...placement }, frame: studioFrame(slot, onSlot, placement), mesh: null,
              exact: null, offGun: false, exactToken: 0, outline: newOutline(), onSlot,
            };
            placed.set(slot, entry);
            project(slot, entry);
            shapeOutline(entry);
            drawOutline();
            return true;
          },
          setPlacement(slot, placement) {
            const entry = placed.get(slot);
            if (!entry) return;
            dropExact(entry);
            entry.placement = { ...placement };
            entry.frame = studioFrame(slot, entry.onSlot, placement);
            project(slot, entry);
            shapeOutline(entry);
            drawOutline();
          },
          async setExact(slot, exact) {
            const entry = placed.get(slot);
            if (!entry) return false;
            dropExact(entry);
            const token = entry.exactToken;
            if (!exact) {
              drawOutline();
              return true;
            }
            if (exact.offGun) {
              entry.offGun = true;
              if (entry.mesh) entry.mesh.visible = false;
              drawOutline();
              return true;
            }
            let bakePending: Promise<StickerBake | null> = Promise.resolve(entry.bake);
            if (exact.ao) {
              const key = `${entry.material.kit}|${exact.ao}`;
              let pending = aoBakes.get(key);
              if (!pending) {
                pending = studioBaker.bake({ ...entry.material, ao: exact.ao }, false, true);
                aoBakes.set(key, pending);
              }
              bakePending = pending;
            }
            const [geometry, bake] = await Promise.all([
              loadMesh(exact.url, exact.vertexCount, exact.indexCount, []).catch(() => null),
              bakePending,
            ]);
            if (!geometry) return false;
            if (state.dead || placed.get(slot) !== entry || entry.exactToken !== token) {
              geometry.dispose();
              return false;
            }
            // In the gun's own space, as a sticker on the gun is: centred with
            // it, and carried by its mesh.
            geometry.translate(-center.x, -center.y, -center.z);
            const shown = bake ?? entry.bake;
            if (shown.normal) geometry.computeTangents?.();
            const exactMesh = new THREE.Mesh(geometry, shown.material);
            exactMesh.renderOrder = 20 + slot;
            mesh.add(exactMesh);
            entry.exact = exactMesh;
            if (entry.mesh) entry.mesh.visible = false;
            drawOutline();
            return true;
          },
          removeSticker(slot) {
            const entry = placed.get(slot);
            if (!entry) return;
            dropExact(entry);
            if (entry.mesh) {
              scene.remove(entry.mesh);
              entry.mesh.geometry.dispose();
            }
            scene.remove(entry.outline);
            entry.outline.geometry.dispose();
            placed.delete(slot);
            if (selected === slot) selected = null;
            drawOutline();
            needsRender = true;
          },
          frameOf(slot) {
            return placed.get(slot)?.frame ?? null;
          },
          slotPlacement(slot) {
            const entry = placed.get(slot);
            const own = frameOfSlot.get(slot);
            if (!entry || !own) return null;
            // placed from its own frame: already in the game's terms
            if (entry.onSlot) return { ...entry.placement };
            if (own.borrowed || own === baseFrame || sameFrame(own, baseFrame)) return { ...entry.placement };
            // The placement in the slot's own terms that puts the sticker
            // where the studio shows it: the centre by a few corrections of
            // the slide (the settle onto the surface is not linear), the
            // size by the two frames' widths, the turn by the angle between
            // the slot's laid-down up and the shown one.
            const target = entry.frame;
            const v = (a: [number, number, number]) => new THREE.Vector3(a[0], a[1], a[2]);
            const ownAcross = v(own.across).normalize(), ownUp = v(own.up).normalize();
            const offset = v(target.centre).sub(v(own.centre));
            const p: StickerPlacement = { across: offset.dot(ownAcross), up: offset.dot(ownUp), rotate: 0, size: 1 };
            for (let i = 0; i < 4; i++) {
              const got = placeStickerFrame(own, p, probe);
              const miss = v(target.centre).sub(v(got.centre));
              if (miss.lengthSq() < 1e-8) break;
              p.across += miss.dot(ownAcross);
              p.up += miss.dot(ownUp);
            }
            const laid = placeStickerFrame(own, p, probe);
            const up0 = v(laid.up), out0 = v(laid.out);
            const side = new THREE.Vector3().crossVectors(up0, out0);
            const wanted = v(target.up);
            const degrees = THREE.MathUtils.radToDeg(Math.atan2(wanted.dot(side), wanted.dot(up0)));
            p.rotate = ((degrees % 360) + 360) % 360;
            p.size = Math.min(2, Math.max(0.5, target.half / Math.max(1e-4, own.half)));
            p.across = Math.min(32, Math.max(-32, p.across));
            p.up = Math.min(16, Math.max(-16, p.up));
            return p;
          },
          placementAt(slot, clientX, clientY) {
            if (!frameOfSlot.has(slot)) return null;
            const frame = fromFrame(slot, placed.get(slot)?.onSlot ?? false);
            aim(clientX, clientY);
            const hit = raycaster.intersectObject(mesh, false)[0];
            if (!hit) return null;
            // The hit in the model's own space, then along the slot's own
            // across and up: the inverse of the slide placeStickerFrame makes.
            const local = mesh.worldToLocal(hit.point.clone()).add(center);
            const offset = local.sub(new THREE.Vector3(...frame.centre));
            const across = offset.dot(new THREE.Vector3(...frame.across));
            const up = offset.dot(new THREE.Vector3(...frame.up));
            return { across, up };
          },
          stickerAt(clientX, clientY) {
            aim(clientX, clientY);
            let best: { slot: number; distance: number } | null = null;
            for (const [slot, entry] of placed) {
              // (the projection is hit-tested even while hidden: a sticker the
              // game would show nowhere can still be dragged back)
              const target = entry.exact ?? entry.mesh;
              if (!target) continue;
              const hit = raycaster.intersectObject(target, false)[0];
              if (hit && (!best || hit.distance < best.distance)) best = { slot, distance: hit.distance };
            }
            return best?.slot ?? null;
          },
          slotNear(clientX, clientY, candidates) {
            aim(clientX, clientY);
            const hit = raycaster.intersectObject(mesh, false)[0];
            if (!hit) return null;
            const local = mesh.worldToLocal(hit.point.clone()).add(center);
            let best: { slot: number; distance: number } | null = null;
            for (const slot of candidates) {
              const frame = frameOfSlot.get(slot);
              if (!frame) continue;
              const distance = local.distanceTo(new THREE.Vector3(...frame.centre));
              if (!best || distance < best.distance) best = { slot, distance };
            }
            return best?.slot ?? null;
          },
          setSpotMarkers(slots, target = null) {
            const wanted = new Set(slots.filter((slot) => frameOfSlot.has(slot)));
            for (const [slot, line] of spotMarkers) line.visible = wanted.has(slot);
            for (const slot of wanted) {
              let line = spotMarkers.get(slot);
              if (!line) {
                line = newOutline();
                const frame = frameOfSlot.get(slot)!;
                shapeLines(line, { centre: frame.centre, out: frame.out, up: frame.up, across: frame.across, half: frame.half });
                disposables.push(line.geometry);
                spotMarkers.set(slot, line);
              }
              line.material = slot === target ? selectedLine : spotLine;
              line.visible = true;
            }
            needsRender = true;
          },
          async setCharm(charm) {
            charmToken++;
            const token = charmToken;
            if (charmGroup) {
              mesh.remove(charmGroup);
              charmGroup.traverse((child) => {
                if (child instanceof THREE.Mesh) {
                  // a CS2 charm's parts are kept for the session (loadCs2Charm)
                  if (!child.userData.shared) child.geometry.dispose();
                  // the slab sticker's own copy of its material (the shared ones stay)
                  if (child.userData.ownMaterial) (child.material as THREE.Material).dispose();
                }
              });
              charmGroup = null;
              needsRender = true;
            }
            if (!charm) return true;
            // the CS2 charms, and the sticker slab, which is CS2's own model too (2.csch)
            let cs2Parts: Cs2CharmPart[] | null = null;
            if (charm.kind >= 100 || charm.kind === 2) {
              cs2Parts = await loadCs2Charm(charm.kind);
              if (state.dead || token !== charmToken) return false;
              if (!cs2Parts && charm.kind >= 100) return false;
            }
            let stickerMaterial: THREE.Material | null = null;
            if (charm.kind === 2 && charm.sticker) {
              let pending = bakes.get(charm.sticker.kit);
              if (!pending) {
                pending = studioBaker.bake(charm.sticker, false, true);
                bakes.set(charm.sticker.kit, pending);
              }
              const bake = await pending;
              if (state.dead || token !== charmToken) return false;
              // Its own copy of the sticker's material: each face seen only
              // from its own side, and solid in the depth buffer, or the far
              // face shows through the near one mirrored (6 Dec 2026).
              if (bake?.material) {
                const own = bake.material.clone();
                // A copy does not bring the hologram with it: the rainbow is drawn by an
                // extra piece of shader hung on the material, which copying leaves behind.
                // A holo sticker in a slab came out as plain paper (11 Dec 2026). Foil and
                // gold are ordinary settings and were copied all along.
                own.onBeforeCompile = bake.material.onBeforeCompile;
                own.customProgramCacheKey = bake.material.customProgramCacheKey;
                own.side = THREE.FrontSide;
                own.depthWrite = true;
                own.polygonOffset = false;
                own.alphaTest = 0.02;
                stickerMaterial = own;
              }
            }
            // where it hangs: slot 0's frame slid, settled on the surface there
            const v = (a: [number, number, number]) => new THREE.Vector3(a[0], a[1], a[2]);
            const frameOut = v(baseFrame.out).normalize();
            let point = v(baseFrame.centre).addScaledVector(v(baseFrame.across), charm.across).addScaledVector(v(baseFrame.up), charm.up);
            let normal = frameOut.clone();
            const hit = probe(point, frameOut);
            if (hit) {
              point = hit.point;
              normal = hit.normal.clone().normalize();
            }
            // straight down the gun (the model's +z is its up), facing out of the surface, turned about the vertical
            const axisZ = new THREE.Vector3(0, 0, 1);
            let facing = normal.clone().addScaledVector(axisZ, -normal.dot(axisZ));
            if (facing.lengthSq() < 1e-8) facing = new THREE.Vector3(0, -1, 0);
            facing.normalize();
            const across0 = new THREE.Vector3().crossVectors(facing, axisZ);
            const turn = THREE.MathUtils.degToRad(charm.rotate);
            const axisY = facing.clone().multiplyScalar(Math.cos(turn)).addScaledVector(across0, Math.sin(turn)).normalize();
            const axisX = new THREE.Vector3().crossVectors(axisY, axisZ);
            const origin = point.clone().addScaledVector(normal, charm.out);
            // Not into the gun (6 Dec 2026): moved further out, a tenth at a time,
            // until no point of the charm is inside the gun, exactly as the game
            // does it (client_stickers.cpp RunCharmJob), so both show the same.
            {
              const charmPoints: THREE.Vector3[] = [];
              const geometries = cs2Parts ? cs2Parts.map((part) => part.geometry) : [];
              const made = cs2Parts ? null : charmParts(charm.kind);
              if (made) {
                for (const g of [made.metal, made.tag, made.glass, made.stickerFront, made.stickerBack]) if (g) geometries.push(g);
              }
              let total = 0;
              for (const g of geometries) total += g.getAttribute('position').count;
              const every = total > 400 ? Math.floor(total / 400) : 1;
              let counted = 0;
              let radius = 0;
              for (const g of geometries) {
                const a = g.getAttribute('position');
                for (let i = 0; i < a.count; i++) {
                  if (counted++ % every !== 0) continue;
                  const c = new THREE.Vector3(a.getX(i), a.getY(i), a.getZ(i));
                  charmPoints.push(c);
                  radius = Math.max(radius, c.length());
                }
              }
              if (made) {
                for (const g of [made.metal, made.tag, made.glass, made.stickerFront, made.stickerBack]) g?.dispose();
              }
              const cell = 0.7, maxExtra = 4, room = 0.1;
              const reach = radius + maxExtra + 1;
              const gunPos = mesh.geometry.getAttribute('position');
              const gunNrm = mesh.geometry.getAttribute('normal');
              const grid = new Map<string, number[]>();
              const keyOf = (x: number, y: number, z: number) => `${x},${y},${z}`;
              const gp = new THREE.Vector3();
              for (let i = 0; i < gunPos.count; i++) {
                gp.set(gunPos.getX(i) + center.x, gunPos.getY(i) + center.y, gunPos.getZ(i) + center.z);
                if (gp.distanceToSquared(origin) > reach * reach) continue;
                const k = keyOf(Math.floor(gp.x / cell), Math.floor(gp.y / cell), Math.floor(gp.z / cell));
                const list = grid.get(k);
                if (list) list.push(i); else grid.set(k, [i]);
              }
              const w = new THREE.Vector3();
              const d = new THREE.Vector3();
              const inside = (extra: number): boolean => {
                const at = origin.clone().addScaledVector(normal, extra);
                for (const c of charmPoints) {
                  w.copy(at).addScaledVector(axisX, c.x).addScaledVector(axisY, c.y).addScaledVector(axisZ, c.z);
                  const cx = Math.floor(w.x / cell), cy = Math.floor(w.y / cell), cz = Math.floor(w.z / cell);
                  let best = cell * cell;
                  let nearest = -1;
                  for (let dx = -1; dx <= 1; dx++) for (let dy = -1; dy <= 1; dy++) for (let dz = -1; dz <= 1; dz++) {
                    const list = grid.get(keyOf(cx + dx, cy + dy, cz + dz));
                    if (!list) continue;
                    for (const i of list) {
                      d.set(w.x - gunPos.getX(i) - center.x, w.y - gunPos.getY(i) - center.y, w.z - gunPos.getZ(i) - center.z);
                      const dd = d.lengthSq();
                      if (dd < best) { best = dd; nearest = i; }
                    }
                  }
                  if (nearest >= 0) {
                    d.set(w.x - gunPos.getX(nearest) - center.x, w.y - gunPos.getY(nearest) - center.y, w.z - gunPos.getZ(nearest) - center.z);
                    if (d.x * gunNrm.getX(nearest) + d.y * gunNrm.getY(nearest) + d.z * gunNrm.getZ(nearest) < room) return true;
                  }
                }
                return false;
              };
              let extra = 0;
              if (gunNrm) while (extra < maxExtra && inside(extra)) extra += 0.1;
              origin.addScaledVector(normal, extra);
            }
            const group = new THREE.Group();
            group.matrixAutoUpdate = false;
            group.matrix.makeBasis(axisX, axisY, axisZ).setPosition(origin.x - center.x, origin.y - center.y, origin.z - center.z);
            if (cs2Parts) {
              for (const part of cs2Parts) {
                // a CS2 charm in its pattern (charmPatterns.ts): its own copy of the material, the
                // pattern's picture swapped in as soon as it is made
                const material = part.material && charm.kind >= 100 && charm.pattern !== undefined
                  ? patternedCharmMaterial(part.material, part.name, charm.pattern, () => { needsRender = true; })
                  : part.material ?? stickerMaterial;
                if (!material) continue;
                const piece = new THREE.Mesh(part.geometry, material);
                if (!part.material) piece.userData.ownMaterial = true;
                // (the patterned copies are kept and let go by charmPatterns.ts)
                piece.userData.shared = true;
                piece.renderOrder = !part.material ? 24 : part.material.transparent ? 27 : 25;
                group.add(piece);
              }
              mesh.add(group);
              group.updateMatrixWorld(true);
              charmGroup = group;
              needsRender = true;
              return true;
            }
            const parts = charmParts(charm.kind);
            const add = (geometry: THREE.BufferGeometry | undefined, material: THREE.Material | null, order: number) => {
              if (!geometry) return;
              if (!material) {
                geometry.dispose();
                return;
              }
              const part = new THREE.Mesh(geometry, material);
              part.renderOrder = order;
              if (material === stickerMaterial) part.userData.ownMaterial = true;
              group.add(part);
            };
            add(parts.metal, charmMetal, 25);
            add(parts.tag, charmTag, 25);
            add(parts.stickerFront, stickerMaterial, 26);
            add(parts.stickerBack, stickerMaterial, 26);
            add(parts.glass, charmGlass, 27);
            mesh.add(group);
            group.updateMatrixWorld(true);
            charmGroup = group;
            needsRender = true;
            return true;
          },
          charmAt(clientX, clientY) {
            if (!charmGroup) return false;
            aim(clientX, clientY);
            return raycaster.intersectObject(charmGroup, true).length > 0;
          },
          charmPlaneAt(clientX, clientY) {
            aim(clientX, clientY);
            mesh.updateMatrixWorld(true);
            const inverse = new THREE.Matrix4().copy(mesh.matrixWorld).invert();
            const ray = raycaster.ray.clone().applyMatrix4(inverse);
            ray.origin.add(center);
            const centre = new THREE.Vector3(...baseFrame.centre);
            const plane = new THREE.Plane().setFromNormalAndCoplanarPoint(new THREE.Vector3(...baseFrame.out).normalize(), centre);
            const point = ray.intersectPlane(plane, new THREE.Vector3());
            if (!point) return null;
            const offset = point.sub(centre);
            return {
              across: offset.dot(new THREE.Vector3(...baseFrame.across)),
              up: offset.dot(new THREE.Vector3(...baseFrame.up)),
            };
          },
          setSelected(slot) {
            selected = slot;
            drawOutline();
            needsRender = true;
          },
          setGrid(on) {
            if (on && !grid) {
              const wire = new THREE.WireframeGeometry(mesh.geometry);
              const wireMaterial = new THREE.LineBasicMaterial({ color: 0x9fd3ff, transparent: true, opacity: 0.16, depthWrite: false });
              grid = new THREE.LineSegments(wire, wireMaterial);
              grid.renderOrder = 90;
              mesh.add(grid);
              disposables.push(wire, wireMaterial);
            }
            if (grid) grid.visible = on;
            needsRender = true;
          },
          setOutlines(on) {
            outlinesOn = on;
            drawOutline();
          },
          setBefore(on) {
            before = on;
            needsRender = true;
          },
          onDrawn(after) {
            drawn = after;
            needsRender = true;
          },
          labelAt(slot, what) {
            mesh.updateMatrixWorld(true);
            const frame = frameAt(slot, what);
            if (!frame) return null;
            const point = toWorld(frame.centre);
            // facing away from the camera: on the other side of the gun
            if (toWorldDir(frame.out).dot(camera.position.clone().sub(point)) <= 0) return null;
            point.addScaledVector(toWorldDir(frame.up), frame.half).addScaledVector(toWorldDir(frame.across), -frame.half);
            point.project(camera);
            if (point.z > 1) return null;
            const canvas = renderer.domElement;
            return { x: ((point.x + 1) / 2) * canvas.clientWidth, y: ((1 - point.y) / 2) * canvas.clientHeight };
          },
          where(slot, what) {
            mesh.updateMatrixWorld(true);
            const frame = frameAt(slot, what);
            return frame ? { centre: frame.centre, half: frame.half, back: behind(frame) } : null;
          },
          lookAt(slot, what) {
            mesh.updateMatrixWorld(true);
            const frame = frameAt(slot, what);
            if (!frame) return false;
            const out = toWorldDir(frame.out);
            // Nearly straight at it, a little from above as the whole gun is seen.
            const from = new THREE.Vector3(out.x, 0, out.z).normalize();
            from.y = THREE.MathUtils.clamp(out.y * 0.6 + 0.1, -0.2, 0.5);
            // The sticker about a third of the picture's height, with the gun around it.
            const high = Math.tan(THREE.MathUtils.degToRad(camera.fov) / 2) * 2;
            const distance = Math.max(radius * 0.4, (frame.half * 2 * 3.2) / high);
            go({ target: toWorld(frame.centre), offset: from.normalize().multiplyScalar(distance) });
            fitted = false;
            return true;
          },
          wholeGun(back) {
            seenFromBack = back ?? seenFromBack;
            go(wholeGun(seenFromBack));
            fitted = true;
          },
          fromBack() {
            const line = camera.position.clone().sub(controls.target);
            return line.dot(toWorldDir(baseFrame.out)) < 0;
          },
          freeStart(free, kept) {
            const first = free[0];
            if (first === undefined) return null;
            const taken: THREE.Vector3[] = [];
            for (const entry of placed.values()) taken.push(new THREE.Vector3(...entry.frame.centre));
            for (const slot of kept) {
              const middle = fixedCentre(slot);
              if (middle) taken.push(middle);
            }
            // Nearer than this and one would cover most of the other.
            const apart = baseFrame.half * 1.8;
            const open = (point: THREE.Vector3) => taken.every((other) => other.distanceTo(point) >= apart);
            for (const slot of [...free].sort((a, b) => a - b)) {
              const frame = frameOfSlot.get(slot);
              // (a spot on the other side of the gun would put it out of sight)
              if (frame && !frame.borrowed && new THREE.Vector3(...frame.out).dot(new THREE.Vector3(...baseFrame.out)) > 0 && open(new THREE.Vector3(...frame.centre))) return { slot, onSlot: true, across: 0, up: 0 };
            }
            // No spot of its own: the nearest clear place beside the first one.
            const step = baseFrame.half * 2.1;
            // Of those, the one with the most gun under it: on a thin barrel only
            // a strip of the sticker would show.
            let best: { across: number; up: number; under: number } | null = null;
            for (const row of [0, -1, 1, -2, 2]) {
              for (let away = row === 0 ? 1 : 0; away <= 8; away += 1) {
                for (const side of away === 0 ? [1] : [1, -1]) {
                  const across = side * away * step;
                  const up = row * step;
                  const frame = placeStickerFrame(baseFrame, { across, up, rotate: 0, size: 1 }, probe);
                  const point = new THREE.Vector3(...frame.centre);
                  const out = new THREE.Vector3(...frame.out);
                  // (nothing under its middle, or a face turned away: an edge, not a side)
                  if (!open(point) || out.dot(new THREE.Vector3(...baseFrame.out)) < 0.7 || !probe(point, out)) continue;
                  let under = 0;
                  for (const x of [-0.7, 0, 0.7]) {
                    for (const y of [-0.7, 0, 0.7]) {
                      const corner = point.clone()
                        .addScaledVector(new THREE.Vector3(...frame.across), x * frame.half)
                        .addScaledVector(new THREE.Vector3(...frame.up), y * frame.half);
                      if (probe(corner, out)) under += 1;
                    }
                  }
                  if (under === 9) return { slot: first, onSlot: false, across, up };
                  if (!best || under > best.under) best = { across, up, under };
                }
              }
            }
            if (best) return { slot: first, onSlot: false, across: best.across, up: best.up };
            return { slot: first, onSlot: false, across: 0, up: 0 };
          },
          setExistingVisible(slot, visible) {
            for (const object of existingBySlot.get(slot) ?? []) object.visible = visible;
            needsRender = true;
          },
          setOrbit(enabled) {
            controls.autoRotate = false;
            controls.enabled = enabled;
            needsRender = true;
          },
          snapshot() {
            draw();
            return renderer.domElement.toDataURL('image/png');
          },
        };
        return handle;
      })()
    : null;

  function resize() {
    const width = Math.max(1, host.clientWidth);
    const height = Math.max(1, host.clientHeight);
    renderer.setSize(width, height, false);
    camera.aspect = width / height;
    camera.updateProjectionMatrix();
    if (fitted) stand(wholeGun(seenFromBack));
    needsRender = true;
  }

  // Which way the weapon lies. Viewmodels run along Source Y with the muzzle
  // at -Y (the origin is at the hands); a model that is longer in X is a
  // world model, muzzle at +X. Source Z is up. In three.js space (after the
  // -90 degree X rotation below) Source (x, y, z) sits at (x, z, -y).
  // (after the pivot above, a standing model's length lies along three.js X
  // like a world model's, so it takes that branch with its own extents.)
  const alongY = !standing && size.y >= size.x;
  const length = standing ? size.z : alongY ? size.y : size.x;
  const height = standing ? size.x : size.z;
  const muzzleDir = alongY ? new THREE.Vector3(0, 0, 1) : new THREE.Vector3(1, 0, 0); // three.js space
  // Camera side: the game's inventory camera (items_game camera_angles) says
  // which side it shows; yaw -135 is the +X,+Y quadrant for a Y-long model.
  // We use the sign and a softened version of the angle (the icons are shot
  // from very close with a wide lens; at a viewer's distance the same yaw
  // would foreshorten the gun too much).
  const yaw = data.camera ? THREE.MathUtils.degToRad(data.camera.angles[1]) : THREE.MathUtils.degToRad(-135);
  const look = new THREE.Vector2(Math.cos(yaw), Math.sin(yaw));  // Source XY, where the camera looks
  const sideSign = alongY ? -Math.sign(look.x) || 1 : -Math.sign(look.y) || 1;
  const towardStock = alongY ? -Math.sign(look.y) || 1 : -Math.sign(look.x) || 1;
  const obliqueness = 0.3;

  // -- the studio's views (20 Dec 2026) --
  // "The gun is much too small in a large empty space": the distance here is
  // the nearest one at which every corner of the gun's own shape is in sight,
  // found by looking, not by the box around it.
  let seenFromBack = false;
  const EDGE = { side: 0.94, up: 0.8, down: 0.9 };
  // Where the camera has to stand to see the whole gun.
  function wholeGun(back: boolean): Standpoint {
    const facing = back ? -1 : 1;
    const from = alongY ? new THREE.Vector3(sideSign * facing, 0, 0) : new THREE.Vector3(0, 0, standing ? facing : -sideSign * facing);
    const stock = alongY ? new THREE.Vector3(0, 0, -towardStock) : new THREE.Vector3(-towardStock, 0, 0);
    const line = from.multiplyScalar(Math.cos(0.2)).add(stock.multiplyScalar(Math.sin(0.2)));
    line.y = 0.12;
    line.normalize();
    mesh.updateMatrixWorld(true);
    const positions = mesh.geometry.getAttribute('position') as THREE.BufferAttribute;
    const every = Math.max(1, Math.floor(positions.count / 1500));
    const points: THREE.Vector3[] = [];
    for (let i = 0; i < positions.count; i += every) {
      points.push(new THREE.Vector3().fromBufferAttribute(positions, i).applyMatrix4(mesh.matrixWorld));
    }
    const right = new THREE.Vector3().crossVectors(new THREE.Vector3(0, 1, 0), line).normalize();
    const up = new THREE.Vector3().crossVectors(line, right).normalize();
    const high = Math.tan(THREE.MathUtils.degToRad(camera.fov) / 2);
    const wide = high * camera.aspect;
    const target = new THREE.Vector3();
    let distance = radius * 3;
    const offset = new THREE.Vector3();
    for (let i = 0; i < 12; i += 1) {
      let left = Infinity, most = -Infinity, low = Infinity, top = -Infinity;
      for (const point of points) {
        offset.copy(point).sub(target);
        const depth = Math.max(0.01, distance - offset.dot(line));
        const x = offset.dot(right) / depth / wide, y = offset.dot(up) / depth / high;
        left = Math.min(left, x); most = Math.max(most, x); low = Math.min(low, y); top = Math.max(top, y);
      }
      const middleY = (EDGE.up - EDGE.down) / 2;
      target.addScaledVector(right, ((left + most) / 2) * distance * wide);
      target.addScaledVector(up, ((low + top) / 2 - middleY) * distance * high);
      distance *= Math.max((most - left) / 2 / EDGE.side, (top - low) / (EDGE.up + EDGE.down));
    }
    return { target, offset: line.multiplyScalar(distance) };
  }
  /** The camera put there at once. */
  function stand(at: Standpoint) {
    flight = null;
    const distance = at.offset.length();
    camera.position.copy(at.target).add(at.offset);
    camera.near = Math.max(0.01, radius / 200);
    camera.far = Math.max(distance, radius) * 20;
    camera.updateProjectionMatrix();
    controls.target.copy(at.target);
    controls.minDistance = Math.min(radius * 0.3, distance);
    controls.maxDistance = Math.max(radius * 9, distance);
    controls.update();
    needsRender = true;
  }
  /** The camera taken there in a third of a second, round the gun and never through it. */
  function go(to: Standpoint) {
    controls.autoRotate = false;
    if (window.matchMedia('(prefers-reduced-motion: reduce)').matches) {
      stand(to);
      return;
    }
    flight = {
      from: { target: controls.target.clone(), offset: camera.position.clone().sub(controls.target) },
      to,
      began: performance.now(),
    };
    needsRender = true;
  }
  // Moves the camera there smoothly.
  function fly() {
    if (!flight) return;
    const { from, to, began } = flight;
    const part = Math.min(1, (performance.now() - began) / 340);
    const eased = 1 - (1 - part) ** 3;
    if (part >= 1) {
      stand(to);
      return;
    }
    const a = new THREE.Spherical().setFromVector3(from.offset);
    const b = new THREE.Spherical().setFromVector3(to.offset);
    let turn = b.theta - a.theta;
    if (turn > Math.PI) turn -= 2 * Math.PI;
    if (turn < -Math.PI) turn += 2 * Math.PI;
    const now = new THREE.Spherical(
      THREE.MathUtils.lerp(a.radius, b.radius, eased), THREE.MathUtils.lerp(a.phi, b.phi, eased), a.theta + turn * eased,
    );
    const on = flight;
    stand({ target: from.target.clone().lerp(to.target, eased), offset: new THREE.Vector3().setFromSpherical(now) });
    flight = on;
  }
  // The player's own hand on the view wins over both.
  controls.addEventListener('start', () => {
    flight = null;
    fitted = false;
  });

  // Puts the camera back.
  function resetView() {
    const vertical = THREE.MathUtils.degToRad(camera.fov) / 2;
    const horizontal = Math.atan(Math.tan(vertical) * camera.aspect);
    const fitWidth = (length / 2) / Math.tan(horizontal);
    const fitHeight = (height / 2) / Math.tan(vertical);
    // The oblique view brings the stock end nearer the lens, so the margin is
    // generous: a rifle cut off at the butt looks like a bug.
    let distance = Math.max(fitWidth, fitHeight, radius * 0.5) * 1.5;
    // Side-on, muzzle to the left, a little from the stock end and above.
    const side = alongY ? new THREE.Vector3(sideSign, 0, 0) : new THREE.Vector3(0, 0, standing ? 1 : -sideSign);
    const stock = alongY ? new THREE.Vector3(0, 0, -towardStock) : new THREE.Vector3(-towardStock, 0, 0);
    // A knife is shown flat-on; the oblique view is for rifles and pistols.
    const oblique = standing ? 0 : obliqueness;
    const dir = side.multiplyScalar(Math.cos(oblique)).add(stock.multiplyScalar(Math.sin(oblique)));
    dir.y = standing ? 0.12 : 0.18;
    dir.normalize();
    void muzzleDir;
    const target = new THREE.Vector3();
    if (iconTarget) {
      distance = (radius / Math.sin(Math.min(vertical, horizontal))) * (camera.aspect < 1 ? 1.02 : 0.8);
      dir.set(0, 0, 1);
      target.copy(iconTarget);
    }
    camera.position.copy(target).add(dir.multiplyScalar(distance));
    camera.near = Math.max(0.01, distance / 200);
    camera.far = distance * 20;
    camera.updateProjectionMatrix();
    controls.target.copy(target);
    controls.minDistance = radius * 0.4;
    controls.maxDistance = distance * 3;
    controls.update();
    needsRender = true;
  }
  resize();
  resetView();

  const observer = new ResizeObserver(resize);
  observer.observe(host);

  let frame = 0;
  const drawnPosition = new THREE.Vector3();
  const drawnQuaternion = new THREE.Quaternion();
  const keyWorld = new THREE.Vector3();
  const cameraLocal = new THREE.Vector3();
  // Which side of the model's length plane the camera is on, +1 being the
  // side the game's icon shows. The rig is mirrored to follow it (see
  // buildIconLightRig); a dead band about the plane keeps a camera sitting
  // end-on from flipping it back and forth.
  let rigSide: 1 | -1 = 1;
  lightRig.setSide(rigSide);
  const loop = () => {
    frame = requestAnimationFrame(loop);
    if (document.hidden) {
      // Redraw once when the window comes back.
      needsRender = true;
      return;
    }
    fly();
    controls.update();
    // Compared exactly, not by the controls' own "changed" threshold, so the
    // weapon comes to rest on the very same frame it always did.
    if (!needsRender && camera.position.equals(drawnPosition) && camera.quaternion.equals(drawnQuaternion)) return;
    needsRender = false;
    drawnPosition.copy(camera.position);
    drawnQuaternion.copy(camera.quaternion);
    {
      pivot.updateMatrixWorld(true);
      cameraLocal.copy(camera.position);
      pivot.worldToLocal(cameraLocal);
      const across = cameraLocal[lightRig.mirrorAxis] * lightRig.mirrorSign;
      const deadBand = cameraLocal.length() * 0.03;
      const side: 1 | -1 = across > deadBand ? 1 : across < -deadBand ? -1 : rigSide;
      if (side !== rigSide) {
        rigSide = side;
        lightRig.setSide(side);
        // The shadow map is drawn once per rig position, not every frame.
        renderer.shadowMap.needsUpdate = true;
      }
    }
    if (key) {
      key.getWorldPosition(keyWorld);
      keyDirView.copy(keyWorld).sub(controls.target).normalize().transformDirection(camera.matrixWorldInverse);
    }
    draw();
    drawn?.();
  };
  loop();

  return {
    resetView,
    studio,
    dispose() {
      state.dead = true;
      cancelAnimationFrame(frame);
      observer.disconnect();
      controls.dispose();
      for (const item of disposables) item.dispose();
      renderer.dispose();
      renderer.forceContextLoss();
      renderer.domElement.remove();
    },
  };
}
