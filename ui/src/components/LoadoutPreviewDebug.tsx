// NOT USED: a page for developers with every number of the first person 3D view.
// Put it in a page by hand when you work on that view.

import { useEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { bridge } from '../bridge/bridge';
import type { ItemPreview, ItemPreviewLoadout } from '../bridge/types';
import './LoadoutPreviewDebug.css';

/**
 * The Loadout combo's DEBUG view (20 Oct 2026). Step one of the combo
 * preview: before any of the real shading is wired up, this draws the two
 * meshes items/preview-loadout returns -- the weapon's viewmodel posed in
 * its idle and the gloves' arms bone-merged onto it -- in flat colours, so
 * it is plain whether the hands sit on the weapon. The panel under it lists
 * what the launcher did (which sequence, how many bones matched) and copies
 * it as text, for the next round of fixes.
 *
 * English only and deliberately plain: it is a tool for checking the
 * launcher's maths, and it goes away when the real combo preview lands.
 */

interface LoadoutPreviewDebugProps {
  weaponItemId: number;
  gloveItemId: number;
  team: 'T' | 'CT';
  title: string;
  onClose: () => void;
}

type Phase = { kind: 'loading' } | { kind: 'ready'; data: ItemPreviewLoadout } | { kind: 'error'; message: string };

interface Viewer {
  setView(view: 'first' | 'orbit'): void;
  setWireframe(on: boolean): void;
  setVisible(part: 'weapon' | 'arms', on: boolean): void;
  dispose(): void;
}

/** The game's default viewmodel_fov (60, horizontal at 4:3) as three.js's vertical field of view. */
const VIEWMODEL_FOV_VERTICAL = (2 * Math.atan(Math.tan((60 * Math.PI) / 360) * 0.75) * 180) / Math.PI;
/**
 * The default viewmodel_offset_x/y/z (1, 1, -1: right, forward, down) as
 * where the eye sits in viewmodel space after the Z-up turn: one unit back,
 * one up, one to the left -- the model moved right, forward and down.
 */
const VIEWMODEL_EYE: [number, number, number] = [-1, 1, -1];

// A page for developers with every number of the 3D view.
export function LoadoutPreviewDebug({ weaponItemId, gloveItemId, team, title, onClose }: LoadoutPreviewDebugProps) {
  const hostRef = useRef<HTMLDivElement>(null);
  const viewerRef = useRef<Viewer | null>(null);
  const [phase, setPhase] = useState<Phase>({ kind: 'loading' });
  const [view, setView] = useState<'first' | 'orbit'>('orbit');
  const [wireframe, setWireframe] = useState(false);
  const [showWeapon, setShowWeapon] = useState(true);
  const [showArms, setShowArms] = useState(true);
  const [copied, setCopied] = useState(false);

  useEffect(() => {
    let cancelled = false;
    setPhase({ kind: 'loading' });
    (async () => {
      const data = await bridge.invoke('items/preview-loadout', { weaponItemId, gloveItemId, team });
      if (cancelled || !hostRef.current) return;
      const viewer = await mountDebugViewer(hostRef.current, data);
      if (cancelled) {
        viewer.dispose();
        return;
      }
      viewerRef.current = viewer;
      setPhase({ kind: 'ready', data });
    })().catch((reason: unknown) => {
      if (!cancelled) setPhase({ kind: 'error', message: reason instanceof Error ? reason.message : String(reason) });
    });
    return () => {
      cancelled = true;
      viewerRef.current?.dispose();
      viewerRef.current = null;
    };
  }, [weaponItemId, gloveItemId, team]);

  useEffect(() => viewerRef.current?.setView(view), [view, phase]);
  useEffect(() => viewerRef.current?.setWireframe(wireframe), [wireframe, phase]);
  useEffect(() => viewerRef.current?.setVisible('weapon', showWeapon), [showWeapon, phase]);
  useEffect(() => viewerRef.current?.setVisible('arms', showArms), [showArms, phase]);

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') onClose();
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose]);

  const report = phase.kind === 'ready' ? debugReport(phase.data) : phase.kind === 'error' ? `error: ${phase.message}` : '';

  return createPortal(
    <div className="lo-debug" role="dialog" aria-modal="true" aria-label={title}>
      <div className="lo-debug__card">
        <header className="lo-debug__head">
          <div>
            <p className="overline">Combo preview · debug</p>
            <h2 className="lo-debug__title">{title}</h2>
          </div>
          <button type="button" className="lo-debug__close" onClick={onClose} aria-label="Close">
            ×
          </button>
        </header>
        <div className="lo-debug__body">
          <div className="lo-debug__view" ref={hostRef}>
            {phase.kind === 'loading' && <p className="lo-debug__status">Posing the weapon and fitting the gloves…</p>}
            {phase.kind === 'error' && <p className="lo-debug__status lo-debug__status--error">{phase.message}</p>}
          </div>
          <aside className="lo-debug__side">
            <div className="lo-debug__controls">
              <div className="lo-debug__seg" role="group" aria-label="Camera">
                <button type="button" aria-pressed={view === 'orbit'} onClick={() => setView('orbit')}>
                  Orbit
                </button>
                <button type="button" aria-pressed={view === 'first'} onClick={() => setView('first')}>
                  First person
                </button>
              </div>
              <label>
                <input type="checkbox" checked={wireframe} onChange={(event) => setWireframe(event.target.checked)} /> Wireframe
              </label>
              <label>
                <input type="checkbox" checked={showWeapon} onChange={(event) => setShowWeapon(event.target.checked)} /> Weapon
                <span className="lo-debug__swatch lo-debug__swatch--weapon" />
              </label>
              <label>
                <input type="checkbox" checked={showArms} onChange={(event) => setShowArms(event.target.checked)} /> Arms
                <span className="lo-debug__swatch lo-debug__swatch--arms" />
              </label>
            </div>
            <pre className="lo-debug__report">{report || '…'}</pre>
            <button
              type="button"
              className="lo-debug__copy"
              disabled={!report}
              onClick={() => {
                void navigator.clipboard?.writeText(report).then(() => setCopied(true));
              }}
            >
              {copied ? 'Copied' : 'Copy these numbers'}
            </button>
          </aside>
        </div>
      </div>
    </div>,
    document.body,
  );
}

/** What the launcher did, as plain text: the thing to paste back. */
function debugReport(data: ItemPreviewLoadout): string {
  const lines: string[] = [];
  const describe = (label: string, preview: ItemPreview | null) => {
    if (!preview?.model) {
      lines.push(`${label}: none`);
      return;
    }
    const model = preview.model;
    const pose = model.pose;
    lines.push(`${label}: ${model.path}`);
    lines.push(`  posed: ${model.posed ? 'yes' : 'no'}${pose?.sequence ? `, sequence "${pose.sequence}"` : ''}`);
    if (pose) {
      lines.push(`  bones: ${pose.boneCount}, merged onto weapon: ${pose.mergedBones}`);
      if (pose.note) lines.push(`  note: ${pose.note}`);
    }
    const size = model.boundsMax.map((max, axis) => (max - model.boundsMin[axis]!).toFixed(1));
    lines.push(`  bounds min ${model.boundsMin.map((v) => v.toFixed(1)).join(' ')}  max ${model.boundsMax.map((v) => v.toFixed(1)).join(' ')}  (size ${size.join(' x ')})`);
    if (preview.notes.length > 0) lines.push(`  notes: ${preview.notes.join('; ')}`);
  };
  lines.push(`weapon: ${data.weaponName}`);
  lines.push(`gloves: ${data.glovesName || '(side default)'}`);
  describe('weapon model', data.weapon);
  describe('arms model', data.arms);
  if (data.debug.armsError) lines.push(`arms error: ${data.debug.armsError}`);
  const weaponPose = data.weapon.model?.pose;
  if (weaponPose) lines.push(`weapon sequences (${weaponPose.sequences.length}): ${weaponPose.sequences.slice(0, 40).join(', ')}`);
  const armsPose = data.arms?.model?.pose;
  if (armsPose && weaponPose) {
    const weaponBones = new Set(weaponPose.bones.map((name) => name.toLowerCase()));
    const unmatched = armsPose.bones.filter((name) => !weaponBones.has(name.toLowerCase()));
    lines.push(`arms bones not on the weapon (${unmatched.length}): ${unmatched.slice(0, 40).join(', ')}`);
    lines.push(`weapon bones (${weaponPose.bones.length}): ${weaponPose.bones.slice(0, 60).join(', ')}`);
  }
  return lines.join('\n');
}

// Turns the game model the launcher sent into something three.js can draw.
async function loadGeometry(THREE: typeof import('three'), preview: ItemPreview) {
  const model = preview.model!;
  const response = await fetch(model.url);
  if (!response.ok) throw new Error(`model download failed (${response.status})`);
  const buffer = await response.arrayBuffer();
  if (buffer.byteLength !== model.vertexCount * 32 + model.indexCount * 4) {
    throw new Error(`${model.path}: file is ${buffer.byteLength} bytes, expected ${model.vertexCount * 32 + model.indexCount * 4}`);
  }
  const interleaved = new THREE.InterleavedBuffer(new Float32Array(buffer, 0, model.vertexCount * 8), 8);
  const geometry = new THREE.BufferGeometry();
  geometry.setAttribute('position', new THREE.InterleavedBufferAttribute(interleaved, 3, 0));
  geometry.setAttribute('normal', new THREE.InterleavedBufferAttribute(interleaved, 3, 3));
  geometry.setIndex(new THREE.BufferAttribute(new Uint32Array(buffer, model.vertexCount * 32, model.indexCount), 1));
  // Hidden materials ($no_draw, $alpha 0) stay hidden, as in the real viewer.
  const hidden = new Set(preview.materials.flatMap((material, index) => (material.hidden ? [index] : [])));
  if (hidden.size > 0) {
    const kept: number[] = [];
    for (const part of model.parts) {
      if (hidden.has(part.material)) continue;
      const index = geometry.getIndex()!.array as Uint32Array;
      for (let i = part.first; i < part.first + part.count; i += 1) kept.push(index[i]!);
    }
    geometry.setIndex(kept);
  }
  return geometry;
}

// Draws the model with its bones and places.
async function mountDebugViewer(host: HTMLElement, data: ItemPreviewLoadout): Promise<Viewer> {
  const THREE = await import('three');
  const { OrbitControls } = await import('three/examples/jsm/controls/OrbitControls.js');

  const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
  renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
  renderer.setSize(host.clientWidth, host.clientHeight);
  host.appendChild(renderer.domElement);

  const scene = new THREE.Scene();
  scene.add(new THREE.HemisphereLight(0xdfe8ff, 0x20242c, 1.4));
  const key = new THREE.DirectionalLight(0xffffff, 2.2);
  key.position.set(-40, 60, 80);
  scene.add(key);

  // Source is Z up; three.js is Y up. Turn the whole rig once. The viewmodel
  // space puts the eye at the origin looking down +X, so after the turn the
  // first-person camera sits at the origin looking down +X too.
  const rig = new THREE.Group();
  rig.rotation.x = -Math.PI / 2;
  scene.add(rig);

  const weaponMaterial = new THREE.MeshStandardMaterial({ color: 0xb8c0cc, roughness: 0.6, metalness: 0.1, side: THREE.DoubleSide });
  const armsMaterial = new THREE.MeshStandardMaterial({ color: 0xd4a24c, roughness: 0.7, metalness: 0, side: THREE.DoubleSide });
  const weapon = new THREE.Mesh(await loadGeometry(THREE, data.weapon), weaponMaterial);
  rig.add(weapon);
  let arms: import('three').Mesh | null = null;
  if (data.arms?.model) {
    arms = new THREE.Mesh(await loadGeometry(THREE, data.arms), armsMaterial);
    rig.add(arms);
  }

  const camera = new THREE.PerspectiveCamera(45, host.clientWidth / Math.max(1, host.clientHeight), 0.5, 2000);
  const controls = new OrbitControls(camera, renderer.domElement);
  controls.enableDamping = true;

  const box = new THREE.Box3().setFromObject(rig);
  const center = box.getCenter(new THREE.Vector3());
  const radius = box.getSize(new THREE.Vector3()).length() / 2 || 20;
  let mode: 'first' | 'orbit' = 'orbit';

  const place = () => {
    if (mode === 'first') {
      camera.fov = VIEWMODEL_FOV_VERTICAL;
      camera.position.set(...VIEWMODEL_EYE);
      controls.target.set(VIEWMODEL_EYE[0] + 1, VIEWMODEL_EYE[1], VIEWMODEL_EYE[2]);
      controls.enabled = false;
      camera.lookAt(VIEWMODEL_EYE[0] + 1, VIEWMODEL_EYE[1], VIEWMODEL_EYE[2]);
    } else {
      camera.fov = 40;
      controls.enabled = true;
      controls.target.copy(center);
      camera.position.copy(center).add(new THREE.Vector3(-radius * 0.6, radius * 0.5, radius * 2.2));
      controls.update();
    }
    camera.updateProjectionMatrix();
  };
  place();

  let frame = 0;
  const tick = () => {
    frame = requestAnimationFrame(tick);
    if (mode === 'orbit') controls.update();
    renderer.render(scene, camera);
  };
  tick();

  const resize = new ResizeObserver(() => {
    renderer.setSize(host.clientWidth, host.clientHeight);
    camera.aspect = host.clientWidth / Math.max(1, host.clientHeight);
    camera.updateProjectionMatrix();
  });
  resize.observe(host);

  return {
    setView(view) {
      mode = view;
      place();
    },
    setWireframe(on) {
      weaponMaterial.wireframe = on;
      armsMaterial.wireframe = on;
    },
    setVisible(part, on) {
      if (part === 'weapon') weapon.visible = on;
      else if (arms) arms.visible = on;
    },
    dispose() {
      cancelAnimationFrame(frame);
      resize.disconnect();
      controls.dispose();
      weapon.geometry.dispose();
      arms?.geometry.dispose();
      weaponMaterial.dispose();
      armsMaterial.dispose();
      renderer.dispose();
      renderer.domElement.remove();
    },
  };
}
