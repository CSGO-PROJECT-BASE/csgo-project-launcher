import * as THREE from 'three';

/**
 * Charm patterns ("Charm Template" in CS2), 8 Dec 2026.
 *
 * A CS2 charm's pattern (0 to 100000) changes its colours the way CS2's own
 * material does: S = pattern / 100000 goes through small sums (hue shift,
 * saturation, brightness, contrast, where a pattern sheet sits) read out of
 * CS2's compiled materials. The game does exactly these sums
 * (GC\charm_patterns.h); this is the Sticker studio's copy, so the pattern the
 * player picks here is the one the game draws.
 *
 * /charms/patterns.json holds a recipe per material (by its file name,
 * kc_db_lighter), /charms/patterns/<name>_<map>.png its maps: the tint mask
 * (where the colours change), Butane Buddy's height on the vial, and for Diner
 * Dog and Lil' Teacup the pattern sheet, with the colour picture without it in
 * <name>_base.jpg.
 */

export const CHARM_PATTERN_MAX = 100000;

interface Recipe {
  kind: 'weapon' | 'liquid';
  tintMask?: boolean;
  maps: string[];
  detail?: boolean;
  detailMasked?: boolean;
  liquidColor?: number[];
  liquidBrightness?: number;
  const: Record<string, number>;
  expr: Record<string, string[]>;
}

let recipesPending: Promise<Record<string, Recipe>> | null = null;
function recipes(): Promise<Record<string, Recipe>> {
  if (!recipesPending) {
    recipesPending = fetch('/charms/patterns.json')
      .then((response) => (response.ok ? response.json() : {}))
      .catch(() => ({}));
  }
  return recipesPending;
}

/** The material's file name: 'models/weapons/charms/kc_db_lighter' -> 'kc_db_lighter'. */
function stemOf(material: string): string {
  return material.split('/').pop() ?? material;
}

/** Whether this charm material changes with its pattern (false until the recipes are in). */
export async function charmMaterialHasPattern(material: string): Promise<boolean> {
  const recipe = (await recipes())[stemOf(material)];
  return !!recipe && Object.keys(recipe.expr).length > 0;
}

/** One of CS2's material sums, in reverse Polish order. */
export function evalPatternSum(tokens: string[], S: number): number {
  const stack: number[] = [];
  const pop = () => stack.pop() ?? 0;
  for (const token of tokens) {
    if (token === 'S') { stack.push(S); continue; }
    const first = token.charAt(0);
    if ((first >= '0' && first <= '9') || first === '.' || (first === '-' && token.length > 1)) { stack.push(Number(token)); continue; }
    switch (token) {
      case '+': case '-': case '*': case '/': case '%': case '==': case '!=': case '>': case '>=': case '<': case '<=':
      case 'pow': case 'min': case 'max': case 'step': {
        const b = pop(), a = pop();
        let r = 0;
        switch (token) {
          case '+': r = a + b; break;
          case '-': r = a - b; break;
          case '*': r = a * b; break;
          case '/': r = b !== 0 ? a / b : 0; break;
          case '%': r = b !== 0 ? a % b : 0; break;
          case '==': r = a === b ? 1 : 0; break;
          case '!=': r = a !== b ? 1 : 0; break;
          case '>': r = a > b ? 1 : 0; break;
          case '>=': r = a >= b ? 1 : 0; break;
          case '<': r = a < b ? 1 : 0; break;
          case '<=': r = a <= b ? 1 : 0; break;
          case 'pow': r = a === 0 && b < 0 ? 0 : Math.pow(Math.abs(a), b); break;
          case 'min': r = Math.min(a, b); break;
          case 'max': r = Math.max(a, b); break;
          default: r = b >= a ? 1 : 0;
        }
        stack.push(r);
        break;
      }
      case 'lerp': case 'clamp': case 'smoothstep': {
        const z = pop(), b = pop(), a = pop();
        if (token === 'lerp') stack.push(a + (b - a) * z);
        else if (token === 'clamp') stack.push(Math.min(Math.max(a, b), z));
        else {
          let x = b !== a ? (z - a) / (b - a) : 0;
          x = Math.min(Math.max(x, 0), 1);
          stack.push(x * x * (3 - 2 * x));
        }
        break;
      }
      default: {
        const a = pop();
        switch (token) {
          case 'neg': stack.push(-a); break;
          case 'frac': stack.push(a - Math.floor(a)); break;
          case 'sin': stack.push(Math.sin(a)); break;
          case 'cos': stack.push(Math.cos(a)); break;
          case 'abs': stack.push(Math.abs(a)); break;
          case 'floor': stack.push(Math.floor(a)); break;
          case 'ceil': stack.push(Math.ceil(a)); break;
          case 'saturate': stack.push(Math.min(Math.max(a, 0), 1)); break;
          case 'sqrt': stack.push(Math.sqrt(Math.max(a, 0))); break;
          case 'sign': stack.push(Math.sign(a)); break;
          case 'exp': stack.push(Math.exp(a)); break;
          case 'sqr': stack.push(a * a); break;
          default: stack.push(0);
        }
      }
    }
  }
  return stack.length ? stack[stack.length - 1]! : 0;
}

function valuesOf(recipe: Recipe, pattern: number): Record<string, number> {
  const S = Math.min(Math.max(Math.round(pattern), 0), CHARM_PATTERN_MAX) / CHARM_PATTERN_MAX;
  const v: Record<string, number> = { ...recipe.const };
  for (const [name, tokens] of Object.entries(recipe.expr)) v[name] = evalPatternSum(tokens, S);
  return v;
}

const pictures = new Map<string, Promise<ImageData | null>>();
// Loads a picture and gives back its dots.
function pictureData(url: string, size: number): Promise<ImageData | null> {
  const key = `${url}|${size}`;
  let pending = pictures.get(key);
  if (!pending) {
    pending = new Promise<ImageData | null>((resolve) => {
      const image = new Image();
      image.onload = () => {
        const canvas = document.createElement('canvas');
        canvas.width = size;
        canvas.height = size;
        const context = canvas.getContext('2d', { willReadFrequently: true });
        if (!context) { resolve(null); return; }
        context.drawImage(image, 0, 0, size, size);
        resolve(context.getImageData(0, 0, size, size));
      };
      image.onerror = () => resolve(null);
      image.src = url;
    });
    pictures.set(key, pending);
  }
  return pending;
}

const toLinearTable = new Float32Array(256);
for (let i = 0; i < 256; i++) {
  const c = i / 255;
  toLinearTable[i] = c <= 0.04045 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4);
}
function toSrgb(c: number): number {
  c = Math.min(Math.max(c, 0), 1);
  return c <= 0.0031308 ? c * 12.92 : 1.055 * Math.pow(c, 1 / 2.4) - 0.055;
}
/** Hue turned about the grey axis, red towards yellow and green for a positive turn (as in the GC). */
function hueMatrix(degrees: number): number[] {
  const a = (degrees * Math.PI) / 180;
  const c = Math.cos(a), s = Math.sin(a), k = 1 / 3, q = Math.sqrt(k);
  return [c + (1 - c) * k, k * (1 - c) - q * s, k * (1 - c) + q * s,
    k * (1 - c) + q * s, c + k * (1 - c), k * (1 - c) - q * s,
    k * (1 - c) - q * s, k * (1 - c) + q * s, c + k * (1 - c)];
}

/**
 * The charm material's colour picture in this pattern, `size` square, or null
 * when the material has no pattern (or its files would not load).
 */
export async function charmPatternPicture(material: string, pattern: number, size = 256): Promise<HTMLCanvasElement | null> {
  const name = stemOf(material);
  const recipe = (await recipes())[name];
  if (!recipe || Object.keys(recipe.expr).length === 0) return null;
  const v = valuesOf(recipe, pattern);
  const map = (tag: string) => (recipe.maps.includes(tag) ? pictureData(`/charms/patterns/${name}_${tag}.png`, size) : Promise.resolve(null));
  const detailed = !!recipe.detail && recipe.maps.includes('detail') && recipe.maps.includes('base');
  const [base, mask, height, detail] = await Promise.all([
    pictureData(detailed ? `/charms/patterns/${name}_base.jpg` : `/charms/${name}.jpg`, size),
    map('mask'),
    map('height'),
    detailed ? pictureData(`/charms/patterns/${name}_detail.png`, 256) : Promise.resolve(null),
  ]);
  if (!base) return null;
  const px = new Uint8ClampedArray(base.data);
  const n = size * size;
  const maskAt = (i: number) => (mask ? mask.data[i * 4]! / 255 : 1);

  if (recipe.kind === 'liquid') {
    if (!mask || !height || !recipe.liquidColor) return null;
    const m = hueMatrix(v.g_flLiquidColorHueShift ?? 0);
    const gain = Math.min(recipe.liquidBrightness ?? 1, 1.6) * 0.75;
    const r0 = recipe.liquidColor[0] ?? 1, g0 = recipe.liquidColor[1] ?? 0, b0 = recipe.liquidColor[2] ?? 0;
    const lc = [0, 1, 2].map((k) => Math.min(Math.max((m[k * 3]! * r0 + m[k * 3 + 1]! * g0 + m[k * 3 + 2]! * b0) * gain, 0), 1) * 255);
    const level = (v.g_flLiquidLevelHeight ?? 0.5) * 255;
    for (let i = 0; i < n; i++) {
      const inside = maskAt(i);
      if (inside <= 0 || height.data[i * 4]! > level) continue;
      const f = 0.85 * inside;
      for (let k = 0; k < 3; k++) px[i * 4 + k] = Math.round(px[i * 4 + k]! * (1 - f) + lc[k]! * f);
    }
  } else {
    if (detailed && detail) {
      const rot = ((v.g_flDetailTexCoordRotation ?? 0) * Math.PI) / 180;
      const cr = Math.cos(rot), sr = Math.sin(rot);
      const sx = v['g_vDetailTexCoordScale.x'] ?? 1, sy = v['g_vDetailTexCoordScale.y'] ?? 1;
      const ox = v['g_vDetailTexCoordOffset.x'] ?? 0, oy = v['g_vDetailTexCoordOffset.y'] ?? 0;
      const dw = detail.width, dh = detail.height;
      for (let y = 0; y < size; y++) {
        for (let x = 0; x < size; x++) {
          const i = y * size + x;
          const cu = (x + 0.5) / size - 0.5, cw = (y + 0.5) / size - 0.5;
          let du = (cu * cr - cw * sr) * sx + 0.5 + ox;
          let dv = (cu * sr + cw * cr) * sy + 0.5 + oy;
          du -= Math.floor(du);
          dv -= Math.floor(dv);
          const di = (Math.min(dh - 1, Math.floor(dv * dh)) * dw + Math.min(dw - 1, Math.floor(du * dw))) * 4;
          const dm = recipe.detailMasked && mask ? maskAt(i) : 1;
          for (let k = 0; k < 3; k++) {
            const d = detail.data[di + k]! / 255;
            px[i * 4 + k] = px[i * 4 + k]! * (1 + (d * 2 - 1) * dm);
          }
        }
      }
    }
    const hue = v.g_fHueShift ?? 0, sat = v.g_fSaturation ?? 1, bri = v.g_fBrightness ?? 1, con = v.g_fContrast ?? 1;
    if (hue !== 0 || sat !== 1 || bri !== 1 || con !== 1) {
      const m = hueMatrix(hue);
      const useMask = !!mask && recipe.maps.includes('mask');
      for (let i = 0; i < n; i++) {
        const f = useMask ? maskAt(i) : 1;
        if (f <= 0) continue;
        let r = toLinearTable[px[i * 4]!]!, g = toLinearTable[px[i * 4 + 1]!]!, b = toLinearTable[px[i * 4 + 2]!]!;
        if (hue !== 0) {
          const nr = m[0]! * r + m[1]! * g + m[2]! * b, ng = m[3]! * r + m[4]! * g + m[5]! * b, nb = m[6]! * r + m[7]! * g + m[8]! * b;
          r = nr; g = ng; b = nb;
        }
        if (sat !== 1) {
          const l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
          r = l + (r - l) * sat; g = l + (g - l) * sat; b = l + (b - l) * sat;
        }
        if (con !== 1) { r = (r - 0.5) * con + 0.5; g = (g - 0.5) * con + 0.5; b = (b - 0.5) * con + 0.5; }
        if (bri !== 1) { r *= bri; g *= bri; b *= bri; }
        const out = [r, g, b];
        for (let k = 0; k < 3; k++) px[i * 4 + k] = Math.round(px[i * 4 + k]! * (1 - f) + toSrgb(out[k]!) * 255 * f);
      }
    }
  }
  const canvas = document.createElement('canvas');
  canvas.width = size;
  canvas.height = size;
  const context = canvas.getContext('2d');
  if (!context) return null;
  context.putImageData(new ImageData(px, size, size), 0, 0);
  return canvas;
}

/**
 * A copy of a CS2 charm material in its pattern: returned at once with the
 * plain colours, its picture swapped in when ready (then `onReady`). Kept for
 * the last few patterns asked for, so dragging the slider does not fill memory.
 */
const patterned = new Map<string, THREE.Material>();
const PATTERNED_KEPT = 12;
// Gives a charm its pattern, worked out from its number.
export function patternedCharmMaterial(base: THREE.Material, material: string, pattern: number, onReady: () => void): THREE.Material {
  const key = `${material}|${Math.round(pattern)}`;
  const have = patterned.get(key);
  if (have) {
    patterned.delete(key);
    patterned.set(key, have); // most recent last
    return have;
  }
  const copy = base.clone();
  patterned.set(key, copy);
  while (patterned.size > PATTERNED_KEPT) {
    const [oldKey, old] = patterned.entries().next().value as [string, THREE.Material];
    patterned.delete(oldKey);
    const map = (old as THREE.MeshStandardMaterial).map;
    if (map && map !== (base as THREE.MeshStandardMaterial).map) map.dispose();
    old.dispose();
  }
  void charmPatternPicture(material, pattern).then((canvas) => {
    if (!canvas || patterned.get(key) !== copy) return;
    const texture = new THREE.CanvasTexture(canvas);
    texture.colorSpace = THREE.SRGBColorSpace;
    texture.anisotropy = 4;
    // the same way up as the plain picture (scene.ts cs2CharmMaterial)
    texture.flipY = false;
    (copy as THREE.MeshStandardMaterial).map = texture;
    copy.needsUpdate = true;
    onReady();
  });
  return copy;
}
