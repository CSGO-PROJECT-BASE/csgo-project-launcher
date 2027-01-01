/**
 * Loading a preview's textures and meshes, and the errors a load can stop with.
 * Split out of scene.ts on 19 Dec 2026, which has the whole story.
 */
import * as THREE from 'three';
import { DDSLoader } from 'three/examples/jsm/loaders/DDSLoader.js';

export class PreviewUnsupportedError extends Error {}

/** Thrown out of mountPreview when the window was closed while it was still loading. */
export class PreviewCancelledError extends Error {}

// -- loading ---------------------------------------------------------------

export type TextureCache = Map<string, Promise<THREE.CompressedTexture | null>>;

export function loadTexture(
  loader: DDSLoader,
  cache: TextureCache,
  url: string | null | undefined,
  repeat: boolean,
  clamp?: Record<string, [boolean, boolean]>,
  volume = false,
): Promise<THREE.CompressedTexture | null> {
  if (!url) return Promise.resolve(null);
  // The VTF's own CLAMPS / CLAMPT flags win over the caller's wish. A volume
  // sheet (its slices stacked down one image, top mip only) is never wrapped
  // or mipmapped by the sampler: the shader picks the slice itself.
  const flags = clamp?.[url];
  const wrapS = repeat && !volume && !flags?.[0] ? THREE.RepeatWrapping : THREE.ClampToEdgeWrapping;
  const wrapT = repeat && !volume && !flags?.[1] ? THREE.RepeatWrapping : THREE.ClampToEdgeWrapping;
  const key = `${url}|${wrapS === THREE.RepeatWrapping ? 'r' : 'c'}${wrapT === THREE.RepeatWrapping ? 'r' : 'c'}${volume ? 'v' : ''}`;
  let pending = cache.get(key);
  if (!pending) {
    pending = loader
      .loadAsync(url)
      .then((texture) => {
        const t = texture as THREE.CompressedTexture;
        const image = t.image as { width?: number } | undefined;
        if (!image || !image.width) return null;  // a file that did not parse
        // Linear: colour conversion happens in the composite shader, so the
        // game's sRGB textures are read as the raw numbers they store.
        t.colorSpace = THREE.NoColorSpace;
        t.wrapS = wrapS;
        t.wrapT = wrapT;
        t.anisotropy = 4;
        if (volume || t.mipmaps.length <= 1) {
          t.generateMipmaps = false;
          t.minFilter = THREE.LinearFilter;
        }
        t.needsUpdate = true;
        return t;
      })
      .catch(() => null);
    cache.set(key, pending);
  }
  return pending;
}

export async function loadMesh(
  url: string,
  vertexCount: number,
  indexCount: number,
  parts: { material: number; first: number; count: number }[],
): Promise<THREE.BufferGeometry> {
  const response = await fetch(url);
  if (!response.ok) throw new Error(`model download failed (${response.status})`);
  const buffer = await response.arrayBuffer();
  const expected = vertexCount * 32 + indexCount * 4;
  if (buffer.byteLength !== expected) {
    throw new Error(`model file is ${buffer.byteLength} bytes, expected ${expected}`);
  }
  const vertices = new Float32Array(buffer, 0, vertexCount * 8);
  const indices = new Uint32Array(buffer, vertexCount * 32, indexCount);

  const interleaved = new THREE.InterleavedBuffer(vertices, 8);
  const geometry = new THREE.BufferGeometry();
  geometry.setAttribute('position', new THREE.InterleavedBufferAttribute(interleaved, 3, 0));
  geometry.setAttribute('normal', new THREE.InterleavedBufferAttribute(interleaved, 3, 3));
  geometry.setAttribute('uv', new THREE.InterleavedBufferAttribute(interleaved, 2, 6));
  geometry.setIndex(new THREE.BufferAttribute(indices, 1));
  for (const part of parts) {
    geometry.addGroup(part.first, part.count, part.material);
  }
  return geometry;
}

/**
 * The flat card a sticker on its own is drawn on: one quad the art's shape,
 * its longest side 10 units, in the same space as the game's models (Source,
 * Z up) so it goes through the viewer like any of them. It stands upright,
 * front facing -Y, which the viewer's Z-up turn brings round to face the
 * camera. The v runs top to bottom, as the game's UVs (and DDS rows) do.
 */
export function stickerCardGeometry(aspect: number): THREE.BufferGeometry {
  const width = aspect >= 1 ? 10 : 10 * aspect;
  const height = aspect >= 1 ? 10 / aspect : 10;
  const card = new THREE.PlaneGeometry(width, height);
  const uv = card.getAttribute('uv');
  for (let i = 0; i < uv.count; i++) uv.setY(i, 1 - uv.getY(i));
  uv.needsUpdate = true;
  // three.js plane (x right, y up, facing +Z) -> Source (x right, z up, facing -Y).
  card.rotateX(Math.PI / 2);
  return card;
}
