/**
 * The charms in the sticker studio.
 * Split out of scene.ts on 19 Dec 2026, which has the whole story.
 */
import * as THREE from 'three';

/**
 * A charm's parts in its own space, as client_stickers.cpp CharmMeshOf builds
 * them: the loop's top at the origin, x across, y facing out, z up, hanging
 * down -z. Sizes in game units (a sticker is 2.4 across).
 */
export function charmParts(kind: number): { metal: THREE.BufferGeometry; tag?: THREE.BufferGeometry; glass?: THREE.BufferGeometry; stickerFront?: THREE.BufferGeometry; stickerBack?: THREE.BufferGeometry } {
  const pieces: THREE.BufferGeometry[] = [];
  // a ring in the plane of y and z (axisX) or x and z (axisY)
  const ring = (z: number, radius: number, wire: number, plane: 'yz' | 'xz') => {
    const g = new THREE.TorusGeometry(radius, wire, 8, 20);
    if (plane === 'yz') g.rotateY(Math.PI / 2); else g.rotateX(Math.PI / 2);
    g.translate(0, 0, z);
    pieces.push(g.index ? g.toNonIndexed() : g);
  };
  // Makes the shape of a sticker slab.
  const slab = (centreZ: number, hx: number, hz: number, hy: number, radius: number, bevel: number) => {
    const shape = new THREE.Shape();
    const x0 = -hx, x1 = hx, y0 = -hz, y1 = hz, r = Math.min(radius, hx, hz);
    shape.moveTo(x0 + r, y0);
    shape.lineTo(x1 - r, y0);
    shape.quadraticCurveTo(x1, y0, x1, y0 + r);
    shape.lineTo(x1, y1 - r);
    shape.quadraticCurveTo(x1, y1, x1 - r, y1);
    shape.lineTo(x0 + r, y1);
    shape.quadraticCurveTo(x0, y1, x0, y1 - r);
    shape.lineTo(x0, y0 + r);
    shape.quadraticCurveTo(x0, y0, x0 + r, y0);
    const depth = Math.max(0.001, 2 * (hy - bevel));
    const g = new THREE.ExtrudeGeometry(shape, { depth, bevelEnabled: true, bevelThickness: bevel, bevelSize: bevel * 0.8, bevelSegments: 3, curveSegments: 6 });
    g.translate(0, 0, -depth / 2);
    g.rotateX(Math.PI / 2);
    g.translate(0, 0, centreZ);
    g.computeVertexNormals();
    return g;
  };
  const merge = (list: THREE.BufferGeometry[]) => {
    let count = 0;
    for (const g of list) count += g.getAttribute('position').count;
    const position = new Float32Array(count * 3), normal = new Float32Array(count * 3);
    let at = 0;
    for (const g of list) {
      const p = g.getAttribute('position') as THREE.BufferAttribute, n = g.getAttribute('normal') as THREE.BufferAttribute;
      for (let i = 0; i < p.count; i++) {
        position.set([p.getX(i), p.getY(i), p.getZ(i)], (at + i) * 3);
        normal.set([n.getX(i), n.getY(i), n.getZ(i)], (at + i) * 3);
      }
      at += p.count;
      g.dispose();
    }
    const out = new THREE.BufferGeometry();
    out.setAttribute('position', new THREE.BufferAttribute(position, 3));
    out.setAttribute('normal', new THREE.BufferAttribute(normal, 3));
    return out;
  };
  // the loop round the gun and the split ring through it
  ring(-0.16, 0.16, 0.04, 'yz');
  ring(-0.38, 0.13, 0.032, 'xz');
  const bottom = -0.5;
  if (kind === 1) {
    ring(bottom - 0.08, 0.1, 0.028, 'yz');
    ring(bottom - 0.24, 0.1, 0.028, 'xz');
    const top = bottom - 0.34;
    return { metal: merge(pieces), tag: slab(top - 0.75, 0.46, 0.75, 0.03, 0.2, 0.015) };
  }
  ring(bottom - 0.1, 0.1, 0.03, 'yz');
  const top = bottom - 0.26;
  const stem = new THREE.CylinderGeometry(0.035, 0.035, 0.12, 10, 1, true);
  stem.rotateX(Math.PI / 2);
  stem.translate(0, 0, top - 0.06);
  pieces.push(stem.index ? stem.toNonIndexed() : stem);
  const middle = top - 0.9;
  const half = 0.9 * 0.84;
  // the sticker inside: a face each way, each reading the right way round from its side
  const front = new THREE.PlaneGeometry(half * 2, half * 2);
  front.rotateY(Math.PI);
  front.rotateX(Math.PI / 2);
  front.translate(0, 0.004, middle);
  const back = new THREE.PlaneGeometry(half * 2, half * 2);
  back.rotateX(Math.PI / 2);
  back.translate(0, -0.004, middle);
  return { metal: merge(pieces), glass: slab(middle, 0.9, 0.9, 0.2, 0.28, 0.07), stickerFront: front, stickerBack: back };
}

/**
 * The CS2 charms (6 Dec 2026): CS2's own models, turned into the small files the
 * game reads (models/weapons/charms/charm_<id>.csch) and kept beside the launcher
 * in assets/charms, which is served at /charms. One part per material, in charm
 * space (the loop's top at the origin, x right, y out of the gun, z up), each
 * with its colour picture in /charms/<material>.jpg. Read once each.
 */
export interface Cs2CharmPart {
  geometry: THREE.BufferGeometry;
  /** Its material's name, models/weapons/charms/<file> (patterns, 8 Dec 2026). */
  name: string;
  /** Null for a sticker slab's sticker, which takes the slab's own sticker. */
  material: THREE.Material | null;
}
const cs2CharmCache = new Map<number, Promise<Cs2CharmPart[] | null>>();
const cs2TextureLoader = new THREE.TextureLoader();
const cs2Materials = new Map<string, THREE.Material>();

// The material of a charm.
function cs2CharmMaterial(name: string): THREE.Material {
  let material = cs2Materials.get(name);
  if (!material) {
    const file = name.split('/').pop() ?? name;
    const texture = cs2TextureLoader.load(`/charms/${file}.jpg`);
    texture.colorSpace = THREE.SRGBColorSpace;
    // The charm files keep their texture positions measured from the top of the
    // picture, as the game reads them. Without this the picture went on upside
    // down, which showed on any charm whose picture is not the same both ways
    // up (Butane Buddy's ball wore the lighter's metal top, 11 Dec 2026).
    texture.flipY = false;
    texture.anisotropy = 4;
    const shiny = /gold|chain|spoon|jewel|crystal|diamond|glitter/.test(file);
    if (file === 'kc_sticker_display_case') {
      // the slab's clear case: the sticker shows through it
      material = new THREE.MeshPhysicalMaterial({
        map: texture, color: 0xffffff, roughness: 0.08, metalness: 0, transparent: true, opacity: 0.35, depthWrite: false,
        clearcoat: 1, clearcoatRoughness: 0.05,
      });
    } else {
      material = new THREE.MeshStandardMaterial({ map: texture, roughness: shiny ? 0.3 : 0.6, metalness: shiny ? 0.6 : 0.05 });
    }
    cs2Materials.set(name, material);
  }
  return material;
}

// Loads the 3D shape of a charm.
export function loadCs2Charm(id: number): Promise<Cs2CharmPart[] | null> {
  let pending = cs2CharmCache.get(id);
  if (!pending) {
    pending = (async () => {
      const response = await fetch(`/charms/${id}.csch`);
      if (!response.ok) return null;
      const buffer = await response.arrayBuffer();
      const view = new DataView(buffer);
      if (buffer.byteLength < 12 || view.getUint32(0, true) !== 0x48435343 /* CSCH */ || view.getUint32(4, true) !== 1) return null;
      const count = view.getUint32(8, true);
      let at = 12;
      const parts: Cs2CharmPart[] = [];
      for (let p = 0; p < count; p++) {
        const nameLength = view.getUint16(at, true);
        at += 2;
        const name = new TextDecoder().decode(new Uint8Array(buffer, at, nameLength));
        at += nameLength;
        const verts = view.getUint32(at, true);
        const indices = view.getUint32(at + 4, true);
        at += 8;
        const floats = (n: number) => {
          const out = new Float32Array(buffer.slice(at, at + n * 4));
          at += n * 4;
          return out;
        };
        const position = floats(verts * 3);
        const normal = floats(verts * 3);
        const uv = floats(verts * 2);
        const index = new Uint16Array(buffer.slice(at, at + indices * 2));
        at += indices * 2;
        const geometry = new THREE.BufferGeometry();
        geometry.setAttribute('position', new THREE.BufferAttribute(position, 3));
        geometry.setAttribute('normal', new THREE.BufferAttribute(normal, 3));
        geometry.setAttribute('uv', new THREE.BufferAttribute(uv, 2));
        geometry.setIndex(new THREE.BufferAttribute(index, 1));
        parts.push({ geometry, name, material: name ? cs2CharmMaterial(name) : null });
      }
      return parts;
    })().catch(() => null);
    cs2CharmCache.set(id, pending);
  }
  return pending;
}
