/**
 * The title card at the start of a highlight clip: what the player did, who
 * they are and where. Drawn here, in the launcher's own page, because the
 * page already has the CS:GO Project font and can draw a name in any
 * alphabet.
 *
 * The card is animated, so it is drawn as THREE pictures stacked in one tall
 * PNG (each 1920 by 1080, see-through background). The clip maker cuts them
 * apart and moves each one on its own:
 *
 *   1. the slab    a slanted blue block carrying the clip type; it slams in
 *   2. the name    the player's name; it slides in after the slab
 *   3. the rest    the project's name, the map and round, a bar per kill,
 *                  and up to three short extras
 */

export interface ClipCardInfo {
  /** The player's launcher username. */
  name: string;
  /** The map as the game names it, e.g. de_inferno. */
  map: string;
  kind: 'ace' | 'multiKill' | 'clutch';
  kills: number;
  versus?: number;
  round: number;
  /** The headline, when the highlight has a name of its own ("HEADSHOT FRENZY"). Otherwise it is worked out from the kind. */
  title?: string;
  /** Up to three short extras shown small under the map ("4 KILLS", "AWP"). */
  tags?: string[];
}

const WIDTH = 1920;
const HEIGHT = 1080;
/** How many pictures are stacked in the card. The clip maker counts on this. */
export const CLIP_CARD_LAYERS = 3;
const ACCENT = '#4e82ff';
const ACCENT_DEEP = '#2a56d8';
const FACE = "'Fraunces Soft', 'Segoe UI', 'Microsoft YaHei', 'Malgun Gothic', sans-serif";
/** Everything lines up on this left edge. */
const LEFT = 150;
/** How far the slanted shapes lean: sideways movement per unit of height. */
const LEAN = 0.27;

/** "1v2 CLUTCH", "ACE", "4K": the few words that say what the clip is. */
export function clipKindLabel(info: Pick<ClipCardInfo, 'kind' | 'kills' | 'versus'>): string {
  if (info.kind === 'clutch') return `1v${Math.max(1, info.versus ?? 1)} CLUTCH`;
  if (info.kind === 'ace' || info.kills >= 5) return 'ACE';
  return `${Math.max(2, info.kills)}K`;
}

/** de_inferno -> Inferno, workshop/123/de_cache -> Cache. */
export function clipMapTitle(map: string): string {
  const last = map.split(/[\\/]/).pop() ?? map;
  const bare = last.replace(/^[a-z]{2,3}_/i, '').replace(/_/g, ' ').trim();
  if (bare.toLowerCase() === 'dust2') return 'Dust II';
  return bare.replace(/\b[a-z]/g, (letter) => letter.toUpperCase());
}

type Spaced = CanvasRenderingContext2D & { letterSpacing: string };

function spacing(ctx: CanvasRenderingContext2D, value: string) {
  try {
    (ctx as Spaced).letterSpacing = value;
  } catch {
    // Older pages have no letter spacing on a canvas; the words are fine without.
  }
}

/** A four-sided shape leaning to the right, from x to x + width, top to bottom. */
function slanted(ctx: CanvasRenderingContext2D, x: number, top: number, width: number, height: number) {
  const lean = height * LEAN;
  ctx.beginPath();
  ctx.moveTo(x + lean, top);
  ctx.lineTo(x + width + lean, top);
  ctx.lineTo(x + width, top + height);
  ctx.lineTo(x, top + height);
  ctx.closePath();
}

/** The card as a PNG, base64 without the "data:" front. Empty if it could not be drawn. */
export async function drawClipIntroCard(info: ClipCardInfo): Promise<string> {
  try {
    await Promise.all([document.fonts.load(`900 100px ${FACE}`), document.fonts.load(`600 50px ${FACE}`)]);
  } catch {
    // The fallback faces still draw the card.
  }
  const canvas = document.createElement('canvas');
  canvas.width = WIDTH;
  canvas.height = HEIGHT * CLIP_CARD_LAYERS;
  const ctx = canvas.getContext('2d');
  if (!ctx) return '';
  ctx.textBaseline = 'alphabetic';
  ctx.textAlign = 'left';
  const kind = (info.title ?? '').trim() || clipKindLabel(info);

  // --- 1. The slab: a slanted blue block with the clip type on it. -------
  ctx.save();
  let kindSize = 172;
  ctx.font = `900 ${kindSize}px ${FACE}`;
  spacing(ctx, '4px');
  let kindWidth = ctx.measureText(kind).width;
  // A long headline is set smaller so the slab never runs off the picture.
  if (kindWidth > 1340) {
    kindSize = Math.max(84, Math.floor((kindSize * 1340) / kindWidth));
    ctx.font = `900 ${kindSize}px ${FACE}`;
    kindWidth = ctx.measureText(kind).width;
  }
  const slabTop = 300;
  const slabHeight = 230;
  const slabWidth = LEFT + kindWidth + 150;
  // It starts off the left edge of the picture, so there is no left end to see.
  const fill = ctx.createLinearGradient(0, 0, slabWidth, 0);
  fill.addColorStop(0, ACCENT_DEEP);
  fill.addColorStop(1, ACCENT);
  ctx.shadowColor = 'rgba(20, 50, 160, 0.55)';
  ctx.shadowBlur = 60;
  ctx.fillStyle = fill;
  slanted(ctx, -400, slabTop, slabWidth + 400, slabHeight);
  ctx.fill();
  ctx.shadowBlur = 0;
  // Two thin stripes after the slab, the same ones the ending's sweep has.
  ctx.fillStyle = '#ffffff';
  slanted(ctx, slabWidth + 26, slabTop, 16, slabHeight);
  ctx.fill();
  ctx.fillStyle = ACCENT;
  slanted(ctx, slabWidth + 70, slabTop, 7, slabHeight);
  ctx.fill();
  // The words lean with the slab.
  ctx.fillStyle = '#ffffff';
  ctx.shadowColor = 'rgba(8, 20, 70, 0.5)';
  ctx.shadowBlur = 18;
  ctx.shadowOffsetY = 5;
  ctx.transform(1, 0, -0.12, 1, 0, 0);
  ctx.fillText(kind, LEFT + 62, slabTop + 115 + kindSize * 0.355);
  spacing(ctx, '0px');
  ctx.restore();

  // --- 2. The name, as big as fits. --------------------------------------
  ctx.save();
  ctx.translate(0, HEIGHT);
  const name = info.name.trim() || 'Player';
  let size = 176;
  ctx.font = `900 ${size}px ${FACE}`;
  const widest = WIDTH - LEFT - 160;
  const measured = ctx.measureText(name).width;
  if (measured > widest) {
    size = Math.max(60, Math.floor((size * widest) / measured));
    ctx.font = `900 ${size}px ${FACE}`;
  }
  ctx.shadowColor = 'rgba(0, 0, 0, 0.6)';
  ctx.shadowBlur = 30;
  ctx.shadowOffsetY = 5;
  ctx.fillStyle = '#ffffff';
  ctx.fillText(name, LEFT, 730, widest);
  ctx.restore();

  // --- 3. The rest: the project, the map and round, a bar per kill. ------
  ctx.save();
  ctx.translate(0, HEIGHT * 2);
  ctx.shadowColor = 'rgba(0, 0, 0, 0.55)';
  ctx.shadowBlur = 22;
  ctx.shadowOffsetY = 3;
  ctx.font = `900 50px ${FACE}`;
  const first = 'CS:GO';
  ctx.fillStyle = '#f5f7fc';
  ctx.fillText(first, LEFT, 196);
  ctx.fillStyle = ACCENT;
  ctx.fillText('PROJECT', LEFT + ctx.measureText(first).width + 15, 196);
  ctx.fillStyle = '#aab6cd';
  ctx.font = `600 34px ${FACE}`;
  spacing(ctx, '7px');
  ctx.fillText('HIGHLIGHT', LEFT + 4, 250);

  // The map and round, with a blue bar in front.
  ctx.shadowBlur = 0;
  ctx.shadowOffsetY = 0;
  ctx.fillStyle = ACCENT;
  slanted(ctx, LEFT - 6, 796, 12, 62);
  ctx.fill();
  ctx.shadowBlur = 22;
  ctx.shadowOffsetY = 3;
  ctx.font = `600 52px ${FACE}`;
  spacing(ctx, '5px');
  ctx.fillStyle = '#e3e9f5';
  const where = clipMapTitle(info.map).toUpperCase();
  const line = info.round > 0 ? `${where}  ·  ROUND ${info.round}` : where;
  ctx.fillText(line, LEFT + 44, 846);
  // One slanted bar for each kill in the highlight.
  const lineEnd = LEFT + 44 + ctx.measureText(line).width;
  spacing(ctx, '0px');
  ctx.shadowBlur = 0;
  ctx.shadowOffsetY = 0;
  const kills = Math.max(0, Math.min(5, info.kills));
  for (let index = 0; index < kills; index += 1) {
    ctx.fillStyle = index % 2 === 0 ? '#ffffff' : ACCENT;
    slanted(ctx, lineEnd + 60 + index * 34, 800, 16, 54);
    ctx.fill();
  }
  // The extras, each in a slanted outline of its own.
  ctx.font = `600 34px ${FACE}`;
  spacing(ctx, '4px');
  let tagLeft = LEFT - 6;
  for (const raw of (info.tags ?? []).slice(0, 3)) {
    const tag = raw.trim().toUpperCase();
    if (!tag) continue;
    const tagWidth = ctx.measureText(tag).width + 56;
    ctx.lineWidth = 3;
    ctx.strokeStyle = ACCENT;
    ctx.fillStyle = 'rgba(11, 14, 19, 0.55)';
    slanted(ctx, tagLeft, 900, tagWidth, 62);
    ctx.fill();
    ctx.stroke();
    ctx.fillStyle = '#e3e9f5';
    ctx.fillText(tag, tagLeft + 28 + 62 * LEAN * 0.5, 943);
    tagLeft += tagWidth + 26;
  }
  spacing(ctx, '0px');
  ctx.restore();

  const url = canvas.toDataURL('image/png');
  const comma = url.indexOf(',');
  return comma < 0 ? '' : url.slice(comma + 1);
}
