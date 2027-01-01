/**
 * The Loadout combo's first-person view (20 Oct 2026): a weapon, in its
 * skin, held in the side's gloves, the way the player sees it in a match.
 *
 * The launcher (items/preview-loadout) hands over both items in one space:
 * the weapon's viewmodel posed in the first frame of its idle, the gloves'
 * first-person arms bone-merged onto it. Each is built with the turntable
 * viewer's own materials (buildItem in scene.ts), so a skin looks the same
 * here as in the inspect window. The camera is the game's: the eye at the
 * viewmodel's origin, looking down +X, nudged by the default
 * viewmodel_offset, with viewmodel_fov on a slider.
 *
 * Animation. With each mesh comes its skin (bind pose, weights) and a
 * skinning matrix per bone per frame for the draw, the idle and the inspect
 * ("lookat01"). The meshes are skinned on the CPU every frame -- twenty-odd
 * thousand vertices, a millisecond or two -- which keeps the composited
 * materials exactly as they are. Stickers and the StatTrak counter ride
 * rigidly on the bone the launcher says they follow. On top, a little
 * breathing and the game's viewmodel lag: the view follows the mouse over
 * the window, the weapon a beat behind it. Reduced motion turns both off.
 */
import * as THREE from 'three';
import { RoomEnvironment } from 'three/examples/jsm/environments/RoomEnvironment.js';

import type { ItemPreviewLoadout, ItemPreviewSkin } from '../../bridge/types';
import { PreviewCancelledError, PreviewUnsupportedError, buildItem, projectSticker } from './scene';
import type { BuiltItem } from './scene';

export interface LoadoutPreviewHandle {
  /** viewmodel_fov, as the game takes it (horizontal at 4:3), 54-68. */
  setFov(fov: number): void;
  /** Plays the inspect, then settles back to the idle. False when there is none. */
  inspect(): boolean;
  readonly canInspect: boolean;
  dispose(): void;
}

/** The game's default viewmodel_offset_x/y/z (1, 1, -1: right, forward, down) as the eye's place in three.js space. */
const EYE = new THREE.Vector3(-1, 1, -1);
const FADE_IN = 0.12;
const FADE_OUT = 0.25;

/** viewmodel_fov (horizontal at 4:3) as a vertical field of view. */
export function viewmodelFovToVertical(fov: number): number {
  return (2 * Math.atan(Math.tan((fov * Math.PI) / 360) * 0.75) * 180) / Math.PI;
}

interface Animation {
  name: string;
  fps: number;
  frames: number;
  bones: number;
  matrices: Float32Array;
}

/** One model's CPU skin: the bind pose and weights, its animations, and the mesh it writes into. */
interface Skinned {
  bind: Float32Array;
  vertexCount: number;
  bones: string[];
  animations: Map<string, Animation>;
  /** The interleaved [p n uv] array the mesh draws from. */
  target: Float32Array;
  buffer: THREE.InterleavedBuffer;
}

async function loadFloats(url: string): Promise<Float32Array> {
  const response = await fetch(url);
  if (!response.ok) throw new Error(`animation download failed (${response.status})`);
  return new Float32Array(await response.arrayBuffer());
}

async function loadSkin(item: BuiltItem, skin: ItemPreviewSkin | undefined): Promise<Skinned | null> {
  if (!skin) return null;
  const position = item.mesh.geometry.getAttribute('position');
  if (!(position instanceof THREE.InterleavedBufferAttribute)) return null;
  const buffer = position.data;
  const target = buffer.array as Float32Array;
  if (target.length < skin.vertexCount * 8) return null;
  const [bind, ...matrices] = await Promise.all([loadFloats(skin.url), ...skin.animations.map((a) => loadFloats(a.url))]);
  if (bind.length < skin.vertexCount * 12) return null;
  const animations = new Map<string, Animation>();
  skin.animations.forEach((a, index) => {
    const data = matrices[index]!;
    if (data.length >= a.frames * a.boneCount * 12) {
      animations.set(a.name, { name: a.name, fps: a.fps, frames: a.frames, bones: a.boneCount, matrices: data });
    }
  });
  if (!animations.has('idle')) return null;
  return { bind, vertexCount: skin.vertexCount, bones: skin.bones, animations, target, buffer };
}

/** A playhead: one animation at a time, cross-faded from the one before. */
interface Playing {
  name: string;
  started: number;
  loop: boolean;
  from: { name: string; time: number } | null;
}

function frameTime(animation: Animation, time: number, loop: boolean): number {
  const length = Math.max(1, animation.frames - 1);
  const frame = time * animation.fps;
  return loop ? frame % length : Math.min(frame, length);
}

/** The skinning matrix of `bone` at a (fractional) frame, into `out` (12 floats). */
function sample(animation: Animation, frame: number, bone: number, out: Float32Array, weight: number, add: boolean) {
  const f0 = Math.floor(frame);
  const f1 = Math.min(animation.frames - 1, f0 + 1);
  const t = frame - f0;
  const a = (f0 * animation.bones + bone) * 12;
  const b = (f1 * animation.bones + bone) * 12;
  const m = animation.matrices;
  for (let k = 0; k < 12; k++) {
    const v = (m[a + k]! * (1 - t) + m[b + k]! * t) * weight;
    out[k] = add ? out[k]! + v : v;
  }
}

// Builds the first person view.
export async function mountLoadoutPreview(host: HTMLElement, data: ItemPreviewLoadout, isCancelled?: () => boolean): Promise<LoadoutPreviewHandle> {
  const disposables: { dispose(): void }[] = [];
  let dead = false;
  const stopIfCancelled = () => {
    if (dead || isCancelled?.()) throw new PreviewCancelledError('the preview was closed');
  };
  const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true, powerPreference: 'high-performance' });
  const teardown = () => {
    for (const item of disposables) item.dispose();
    renderer.dispose();
    renderer.forceContextLoss();
    renderer.domElement.remove();
  };
  try {
    if (!renderer.extensions.has('WEBGL_compressed_texture_s3tc')) {
      throw new PreviewUnsupportedError('S3TC textures are not supported');
    }
    renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
    renderer.shadowMap.enabled = true;
    renderer.shadowMap.type = THREE.PCFSoftShadowMap;
    renderer.outputColorSpace = THREE.SRGBColorSpace;
    // The inspect window's tone curve (linear to a knee, then a soft
    // shoulder; scene.ts installs it), a little less exposed than the icon
    // rig's 2.5 because these lights are brighter than the icon renderer's.
    renderer.toneMapping = THREE.CustomToneMapping;
    renderer.toneMappingExposure = 1.6;
    renderer.setClearColor(0x000000, 0);
    host.appendChild(renderer.domElement);

    const scene = new THREE.Scene();
    const pmrem = new THREE.PMREMGenerator(renderer);
    const room = new RoomEnvironment();
    const envMap = pmrem.fromScene(room, 0.04).texture;
    scene.environment = envMap;
    scene.environmentIntensity = 0.35;
    room.dispose();
    disposables.push(pmrem, envMap);
    scene.add(new THREE.AmbientLight(0xffffff, 0.08 * Math.PI));

    // Lights for a viewmodel, in three.js space (x forward, y up, z right):
    // a warm key from above and to the left that throws the weapon's shadow
    // on the hands, a cool fill from the right, and a rim from ahead.
    const key = new THREE.DirectionalLight(0xfff1e0, 2.6);
    key.position.set(12, 55, -38);
    key.target.position.set(24, -8, 4);
    key.castShadow = true;
    key.shadow.mapSize.set(2048, 2048);
    key.shadow.bias = -0.0004;
    key.shadow.normalBias = 0.04;
    const shadowCamera = key.shadow.camera;
    shadowCamera.left = -32;
    shadowCamera.right = 32;
    shadowCamera.top = 32;
    shadowCamera.bottom = -32;
    shadowCamera.near = 1;
    shadowCamera.far = 160;
    scene.add(key, key.target);
    const fill = new THREE.DirectionalLight(0xc6d8ff, 0.7);
    fill.position.set(6, -4, 50);
    fill.target.position.set(24, -8, 4);
    scene.add(fill, fill.target);
    const rim = new THREE.DirectionalLight(0xffffff, 1.1);
    rim.position.set(90, 30, 10);
    rim.target.position.set(20, -8, 4);
    scene.add(rim, rim.target);

    const keyDirView = new THREE.Vector3();
    const ctx = { renderer, disposables, stopIfCancelled, keyDirView };
    const weapon = await buildItem(ctx, data.weapon, false);
    stopIfCancelled();
    const arms = data.arms ? await buildItem(ctx, data.arms, false) : null;
    stopIfCancelled();

    // The viewmodel hangs off a pivot at the eye, so the lag can turn it
    // about the eye the way the game swings it.
    const pivot = new THREE.Group();
    pivot.position.copy(EYE);
    const viewmodel = new THREE.Group();
    viewmodel.position.copy(EYE).negate();
    pivot.add(viewmodel);
    scene.add(pivot);
    for (const item of [weapon, arms]) {
      if (!item) continue;
      item.mesh.frustumCulled = false;
      item.mesh.castShadow = true;
      item.mesh.receiveShadow = true;
      viewmodel.add(item.mesh);
    }

    // Stickers the player moved and the game has no model for: projected
    // onto the weapon where it now stands (the idle's first frame), then
    // kept in the weapon's own space so they ride on it like the others.
    const projectedRiders: { mesh: THREE.Mesh; sticker: (typeof weapon.projectedStickers)[number]['sticker'] }[] = [];
    if (weapon.projectedStickers.length > 0) {
      scene.updateMatrixWorld(true);
      const toLocal = weapon.mesh.matrixWorld.clone().invert();
      for (const { sticker, material, order } of weapon.projectedStickers) {
        if (!sticker.frame) continue;
        const decal = projectSticker(weapon.mesh, sticker.frame, new THREE.Vector3());
        if (!decal) continue;
        decal.applyMatrix4(toLocal);
        disposables.push(decal);
        const decalMesh = new THREE.Mesh(decal, material);
        decalMesh.renderOrder = order;
        weapon.mesh.add(decalMesh);
        projectedRiders.push({ mesh: decalMesh, sticker });
      }
    }

    // -- animation --
    const [weaponSkin, armsSkin] = await Promise.all([
      loadSkin(weapon, data.weapon.skin).catch(() => null),
      arms && data.arms ? loadSkin(arms, data.arms.skin).catch(() => null) : Promise.resolve(null),
    ]);
    stopIfCancelled();
    const skins = [weaponSkin, armsSkin].filter((s): s is Skinned => s !== null);
    const animated = weaponSkin !== null;

    // The rigid riders: each sticker and the counter follow one weapon bone,
    // by that bone's change from the pose the meshes were built in (the
    // idle's first frame).
    const riders: { object: THREE.Object3D; bone: number }[] = [];
    if (weaponSkin) {
      const boneIndex = (name: string | undefined) => (name ? weaponSkin.bones.findIndex((b) => b.toLowerCase() === name.toLowerCase()) : -1);
      for (const { mesh, sticker } of [...weapon.stickerMeshes, ...projectedRiders]) {
        const bone = boneIndex(sticker.follow);
        if (bone >= 0) riders.push({ object: mesh, bone });
      }
      const statTrakBone = boneIndex(data.weapon.statTrak?.follow);
      if (weapon.statTrakMesh && statTrakBone >= 0) riders.push({ object: weapon.statTrakMesh, bone: statTrakBone });
      for (const rider of riders) rider.object.matrixAutoUpdate = false;
    }
    const restInverse = new Map<number, THREE.Matrix4>();
    const idle = weaponSkin?.animations.get('idle');
    const toMatrix4 = (m: Float32Array, target = new THREE.Matrix4()) =>
      target.set(m[0]!, m[1]!, m[2]!, m[3]!, m[4]!, m[5]!, m[6]!, m[7]!, m[8]!, m[9]!, m[10]!, m[11]!, 0, 0, 0, 1);
    if (idle) {
      const scratch = new Float32Array(12);
      for (const { bone } of riders) {
        sample(idle, 0, bone, scratch, 1, false);
        restInverse.set(bone, toMatrix4(scratch).invert());
      }
    }

    const clock = { now: 0 };
    let playing: Playing = {
      name: weaponSkin?.animations.has('draw') ? 'draw' : 'idle',
      started: 0,
      loop: !weaponSkin?.animations.has('draw'),
      from: null,
    };
    const lengthOf = (name: string) => {
      const animation = weaponSkin?.animations.get(name);
      return animation ? (animation.frames - 1) / animation.fps : 0;
    };
    const play = (name: string, loop: boolean) => {
      playing = { name, started: clock.now, loop, from: { name: playing.name, time: clock.now - playing.started } };
    };

    const blended = new Float32Array(12);
    const scratch = new Float32Array(12);
    // Each skinned model: blend the bone matrices for this instant, then
    // write every vertex's posed position and normal into its mesh.
    function skinModel(model: Skinned, layers: { animation: Animation; frame: number; weight: number }[]) {
      const boneCount = layers[0]!.animation.bones;
      const palette = new Float32Array(boneCount * 12);
      for (let bone = 0; bone < boneCount; bone++) {
        // (each layer after the first adds into scratch: the blend)
        layers.forEach((layer, index) => sample(layer.animation, layer.frame, bone, scratch, layer.weight, index > 0));
        palette.set(scratch, bone * 12);
      }
      const { bind, target, vertexCount } = model;
      for (let v = 0; v < vertexCount; v++) {
        const s = v * 12;
        const w0 = bind[s + 6]!, w1 = bind[s + 7]!, w2 = bind[s + 8]!;
        const b0 = bind[s + 9]! * 12, b1 = bind[s + 10]! * 12, b2 = bind[s + 11]! * 12;
        for (let k = 0; k < 12; k++) {
          blended[k] = palette[b0 + k]! * w0 + (w1 > 0 ? palette[b1 + k]! * w1 : 0) + (w2 > 0 ? palette[b2 + k]! * w2 : 0);
        }
        const px = bind[s]!, py = bind[s + 1]!, pz = bind[s + 2]!;
        const nx = bind[s + 3]!, ny = bind[s + 4]!, nz = bind[s + 5]!;
        const o = v * 8;
        target[o] = blended[0]! * px + blended[1]! * py + blended[2]! * pz + blended[3]!;
        target[o + 1] = blended[4]! * px + blended[5]! * py + blended[6]! * pz + blended[7]!;
        target[o + 2] = blended[8]! * px + blended[9]! * py + blended[10]! * pz + blended[11]!;
        let qx = blended[0]! * nx + blended[1]! * ny + blended[2]! * nz;
        let qy = blended[4]! * nx + blended[5]! * ny + blended[6]! * nz;
        let qz = blended[8]! * nx + blended[9]! * ny + blended[10]! * nz;
        const length = Math.hypot(qx, qy, qz) || 1;
        qx /= length; qy /= length; qz /= length;
        target[o + 3] = qx;
        target[o + 4] = qy;
        target[o + 5] = qz;
      }
      model.buffer.needsUpdate = true;
    }

    /** The layers for this instant: the current animation, and the one it is fading from. */
    function layersFor(model: Skinned) {
      const layers: { animation: Animation; frame: number; weight: number }[] = [];
      const current = model.animations.get(playing.name) ?? model.animations.get('idle')!;
      const elapsed = clock.now - playing.started;
      const fade = playing.name === 'idle' ? FADE_OUT : FADE_IN;
      const mix = playing.from ? Math.min(1, elapsed / fade) : 1;
      if (playing.from && mix < 1) {
        const previous = model.animations.get(playing.from.name);
        if (previous) {
          const previousLoops = playing.from.name === 'idle';
          layers.push({ animation: previous, frame: frameTime(previous, playing.from.time + elapsed, previousLoops), weight: 1 - mix });
        }
      }
      layers.push({ animation: current, frame: frameTime(current, elapsed, playing.loop), weight: layers.length > 0 ? mix : 1 });
      return layers;
    }

    function animate() {
      if (!animated) return;
      // A one-shot that has played out hands over to the idle.
      if (!playing.loop && clock.now - playing.started >= lengthOf(playing.name)) play('idle', true);
      for (const model of skins) skinModel(model, layersFor(model));
      if (weaponSkin && riders.length > 0) {
        const layers = layersFor(weaponSkin);
        const current = new THREE.Matrix4();
        for (const { object, bone } of riders) {
          layers.forEach((layer, index) => sample(layer.animation, layer.frame, bone, scratch, layer.weight, index > 0));
          const rest = restInverse.get(bone);
          if (!rest) continue;
          toMatrix4(scratch, current).multiply(rest);
          object.matrix.copy(current);
          object.matrixWorldNeedsUpdate = true;
        }
      }
    }

    // -- camera, sway, lag --
    const camera = new THREE.PerspectiveCamera(viewmodelFovToVertical(60), 1, 0.5, 2000);
    camera.position.copy(EYE);
    // Yaw about the world's up, then pitch about the camera's right. A
    // three.js camera looks down -Z, so the yaw starts a quarter turn round,
    // looking down +X.
    camera.rotation.order = 'YXZ';
    const BASE_YAW = -Math.PI / 2;
    const lookTarget = { yaw: 0, pitch: 0 };
    const look = { yaw: 0, pitch: 0 };
    const lagged = { yaw: 0, pitch: 0 };
    const reduced = window.matchMedia?.('(prefers-reduced-motion: reduce)').matches ?? false;
    const onPointerMove = (event: PointerEvent) => {
      const box = renderer.domElement.getBoundingClientRect();
      const nx = ((event.clientX - box.left) / Math.max(1, box.width)) * 2 - 1;
      const ny = ((event.clientY - box.top) / Math.max(1, box.height)) * 2 - 1;
      lookTarget.yaw = THREE.MathUtils.degToRad(-nx * 3.5);
      lookTarget.pitch = THREE.MathUtils.degToRad(-ny * 2.2);
    };
    const onPointerLeave = () => {
      lookTarget.yaw = 0;
      lookTarget.pitch = 0;
    };
    renderer.domElement.addEventListener('pointermove', onPointerMove);
    renderer.domElement.addEventListener('pointerleave', onPointerLeave);

    function resize() {
      const width = Math.max(1, host.clientWidth);
      const height = Math.max(1, host.clientHeight);
      renderer.setSize(width, height, false);
      camera.aspect = width / height;
      camera.updateProjectionMatrix();
    }
    resize();
    const observer = new ResizeObserver(resize);
    observer.observe(host);

    let frame = 0;
    let last = performance.now();
    const loop = () => {
      frame = requestAnimationFrame(loop);
      // Not while the launcher is hidden, nor while another window -- the
      // game -- has the focus (22 Oct 2026): this scene draws every frame
      // (the idle sway), and on a second screen beside a match that was a
      // full 3D render at the monitor's refresh rate, all match long.
      if (document.hidden || !document.hasFocus()) {
        last = performance.now();
        return;
      }
      const now = performance.now();
      const dt = Math.min(0.1, (now - last) / 1000);
      last = now;
      clock.now += dt;
      animate();

      if (!reduced) {
        // The view eases toward the mouse; the weapon follows the view a
        // beat late (CalcViewModelLag), and breathes.
        const ease = 1 - Math.exp(-dt * 9);
        const lag = 1 - Math.exp(-dt * 4.5);
        look.yaw += (lookTarget.yaw - look.yaw) * ease;
        look.pitch += (lookTarget.pitch - look.pitch) * ease;
        lagged.yaw += (look.yaw - lagged.yaw) * lag;
        lagged.pitch += (look.pitch - lagged.pitch) * lag;
        const t = clock.now;
        const breathe = Math.sin((t * Math.PI * 2) / 4.2);
        camera.rotation.set(look.pitch, BASE_YAW + look.yaw, 0);
        // The viewmodel's own frame looks down +X with Z to the right: yaw
        // about Y, pitch about Z (nose up is +), a whisper of roll about X.
        pivot.rotation.set(
          Math.sin((t * Math.PI * 2) / 5.3) * 0.004,
          lagged.yaw + Math.sin((t * Math.PI * 2) / 6.1) * 0.003,
          lagged.pitch + breathe * 0.0035,
          'YZX',
        );
        pivot.position.set(EYE.x, EYE.y + breathe * 0.06, EYE.z);
      } else {
        camera.rotation.set(0, BASE_YAW, 0);
      }
      renderer.render(scene, camera);
    };
    loop();

    let disposed = false;
    return {
      canInspect: animated && (weaponSkin?.animations.has('inspect') ?? false),
      setFov(fov: number) {
        camera.fov = viewmodelFovToVertical(Math.min(68, Math.max(54, fov)));
        camera.updateProjectionMatrix();
      },
      inspect() {
        if (!animated || !weaponSkin?.animations.has('inspect')) return false;
        play('inspect', false);
        return true;
      },
      dispose() {
        if (disposed) return;
        disposed = true;
        dead = true;
        cancelAnimationFrame(frame);
        observer.disconnect();
        renderer.domElement.removeEventListener('pointermove', onPointerMove);
        renderer.domElement.removeEventListener('pointerleave', onPointerLeave);
        teardown();
      },
    };
  } catch (error) {
    dead = true;
    try {
      teardown();
    } catch {
      // Best effort: the original error is the one worth reporting.
    }
    throw error;
  }
}
