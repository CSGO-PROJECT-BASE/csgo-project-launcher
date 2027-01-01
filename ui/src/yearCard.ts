/**
 * Your 2026 (23 Dec 2026, game-designer "Design 3b - Build list, Your 2026",
 * parts 5 and 6): the year card's picture, 1080 by 1350, drawn here in the
 * launcher's own page the way clipCard.ts draws clip titles, so the player's
 * name shows in any alphabet and the words in their language.
 *
 * The figures come from the host (YearCardService) and are only shown, never
 * worked out here. The card holds no name: the player's own launcher name is
 * added at the moment they look, and only when "Show my name" is on.
 */

import type { MessageKey } from './i18n/catalog';
import { mapTitle } from './radar';
import { SMALL_LOGO_URL } from './assets';

/** The host's card, year_card::make_card. Fields are there only when the card has them. */
export interface YearCard {
  /** Year recap (24 Dec 2026): 'ours' is a held card, shown as "What we did with 2026" only. */
  card: 'full' | 'small' | 'here' | 'none' | 'ours';
  why?: string;
  kind?: '5v5' | 'wingman';
  matches?: number;
  won?: number;
  /** [map, matches on it] */
  map?: [string, number];
  /** [gun, kills] */
  gun?: [string, number];
  /** [biggest number with a win, clutches won] */
  clutch?: [number, number];
  best?: { kills: number; map: string; won?: [number, number] };
  headshots?: number;
  days?: number;
  /** [UK date, map] */
  first?: [string, string];
  /** Year recap (24 Dec 2026): different UK days, when 2 or more. */
  daysPlayed?: number;
  /** Year recap: up to three, in the host's order. */
  facts?: YearFact[];
}

/** One fun fact of the year recap (year_card.cpp add_recap_facts). */
export interface YearFact {
  fact: 'busiestDay' | 'winsInRow' | 'mvps' | 'rounds' | 'headshots';
  n: number;
  /** busiestDay only: the UK date. */
  date?: string;
}

/** "What we did with 2026", the same for everyone. Lines are there only when known. */
export interface YearOurs {
  matches?: number;
  busiestDay?: string;
  updates?: number;
  /** [October, December] players a day, only when December is higher. */
  playersADay?: [number, number];
}

export interface YearPictureOptions {
  /** '' leaves the name line out. */
  name: string;
  /** '' leaves the friend code out. */
  friendCode: string;
  /** The dates under the picture, "2026-09-04" and "2026-12-31". */
  from: string;
  to: string;
  t: (key: MessageKey) => string;
  /** The BCP-47 tag dates are written in. */
  locale: string;
  rtl: boolean;
}

export const YEAR_PICTURE_WIDTH = 1080;
export const YEAR_PICTURE_HEIGHT = 1350;
const ACCENT = '#4e82ff';
const ACCENT_DEEP = '#2a56d8';
const TEXT = '#f5f7fc';
const SOFT = '#aab6cd';
const FACE = "'Fraunces Soft', 'Segoe UI', 'Microsoft YaHei', 'Malgun Gothic', sans-serif";
const LEFT = 80;
const RIGHT = YEAR_PICTURE_WIDTH - 80;
const LEAN = 0.27;

/** One or many: "1 match", "2 matches". With a locale the number is grouped the player's way ("1,204"). */
export function countWords(t: (key: MessageKey) => string, base: string, n: number, locale?: string): string {
  let shown = String(n);
  if (locale) {
    try {
      shown = new Intl.NumberFormat(locale).format(n);
    } catch {
      // The plain number, then.
    }
  }
  return t(`${base}.${n === 1 ? 'one' : 'other'}` as MessageKey).replace('{n}', shown);
}

/** Dates in English are written the UK way ("4 September 2026"), as the recap's own words are. */
function dateLocale(locale: string): string {
  return locale === 'en' ? 'en-GB' : locale;
}

/** "2026-09-04" in the player's language: "4 September 2026". */
export function yearDate(date: string, locale: string): string {
  const parts = /^(\d{4})-(\d{2})-(\d{2})$/.exec(date);
  if (!parts) return date;
  const when = new Date(Date.UTC(Number(parts[1]), Number(parts[2]) - 1, Number(parts[3])));
  try {
    return new Intl.DateTimeFormat(dateLocale(locale), { day: 'numeric', month: 'long', year: 'numeric', timeZone: 'UTC' }).format(when);
  } catch {
    return date;
  }
}

/** The text from Copy text. No hashtag, on purpose (build list part 6). */
export function yearShareText(card: YearCard, t: (key: MessageKey) => string): string {
  if (card.card === 'here' || !card.map) return t('yr.shareHere');
  return t('yr.share')
    .replace('{n}', String(card.matches ?? 0))
    .replace('{map}', mapTitle(card.map[0]));
}

interface Box {
  title: string;
  value: string;
  sub: string;
}

/** The boxes, in the order the build list gives them. */
export function yearBoxes(card: YearCard, t: (key: MessageKey) => string, locale: string): Box[] {
  const boxes: Box[] = [];
  if (card.card === 'here') {
    boxes.push({ title: t('yr.pic.soFar'), value: countWords(t, 'yr.pic.matches', card.matches ?? 0, locale), sub: '' });
    if (card.best) {
      boxes.push({
        title: t('yr.pic.bestSoFar'),
        value: countWords(t, 'yr.pic.kills', card.best.kills),
        sub: mapTitle(card.best.map),
      });
    }
    return boxes;
  }
  if (card.map) {
    boxes.push({ title: t('yr.pic.map'), value: mapTitle(card.map[0]), sub: countWords(t, 'yr.pic.matches', card.map[1], locale) });
  }
  if (card.gun) {
    boxes.push({ title: t('yr.pic.gun'), value: card.gun[0], sub: countWords(t, 'yr.pic.kills', card.gun[1], locale) });
  }
  if (card.best) {
    const where = mapTitle(card.best.map);
    boxes.push({
      title: t('yr.pic.best'),
      value: countWords(t, 'yr.pic.kills', card.best.kills),
      sub: card.best.won
        ? t('yr.pic.bestWon').replace('{map}', where).replace('{a}', String(card.best.won[0])).replace('{b}', String(card.best.won[1]))
        : where,
    });
  }
  if (card.clutch) {
    boxes.push({
      title: t('yr.pic.clutch'),
      value: t('yr.pic.clutchVs').replace('{n}', String(card.clutch[0])),
      sub: countWords(t, 'yr.pic.clutches', card.clutch[1], locale),
    });
  }
  if (typeof card.headshots === 'number') {
    boxes.push({ title: t('yr.pic.hs'), value: String(card.headshots), sub: t('yr.pic.hsSub') });
  }
  if (typeof card.days === 'number') {
    boxes.push({ title: t('yr.pic.days'), value: String(card.days), sub: t('yr.pic.daysSub') });
  }
  if (card.card === 'small' && card.first) {
    boxes.push({ title: t('yr.pic.first'), value: yearDate(card.first[0], locale), sub: mapTitle(card.first[1]) });
  }
  return boxes.slice(0, 4);
}

type Spaced = CanvasRenderingContext2D & { letterSpacing: string };

function spacing(ctx: CanvasRenderingContext2D, value: string) {
  try {
    (ctx as Spaced).letterSpacing = value;
  } catch {
    // Older pages have no letter spacing on a canvas; the words are fine without.
  }
}

function slanted(ctx: CanvasRenderingContext2D, x: number, top: number, width: number, height: number) {
  const lean = height * LEAN;
  ctx.beginPath();
  ctx.moveTo(x + lean, top);
  ctx.lineTo(x + width + lean, top);
  ctx.lineTo(x + width, top + height);
  ctx.lineTo(x, top + height);
  ctx.closePath();
}

/** Writes text at most maxWidth wide, made smaller (down to min) when it would not fit. */
function fitted(
  ctx: CanvasRenderingContext2D,
  text: string,
  x: number,
  y: number,
  maxWidth: number,
  size: number,
  weight: number,
  min: number,
) {
  let at = size;
  ctx.font = `${weight} ${at}px ${FACE}`;
  const width = ctx.measureText(text).width;
  if (width > maxWidth) {
    at = Math.max(min, Math.floor((size * maxWidth) / width));
    ctx.font = `${weight} ${at}px ${FACE}`;
  }
  ctx.fillText(text, x, y, maxWidth);
}

/** The card as a canvas, or null when it could not be drawn. */
export async function drawYearPicture(card: YearCard, options: YearPictureOptions): Promise<HTMLCanvasElement | null> {
  try {
    await Promise.all([document.fonts.load(`900 100px ${FACE}`), document.fonts.load(`600 50px ${FACE}`)]);
  } catch {
    // The fallback faces still draw the card.
  }
  const { t } = options;
  const canvas = document.createElement('canvas');
  canvas.width = YEAR_PICTURE_WIDTH;
  canvas.height = YEAR_PICTURE_HEIGHT;
  const ctx = canvas.getContext('2d');
  if (!ctx) return null;
  ctx.textBaseline = 'alphabetic';
  ctx.textAlign = 'left';
  ctx.direction = options.rtl ? 'rtl' : 'ltr';
  // With right-to-left words the left edge is still the left edge.
  if (options.rtl) ctx.textAlign = 'left';

  // The background: the launcher's deep blue, and the two stripes the clips have.
  const back = ctx.createLinearGradient(0, 0, YEAR_PICTURE_WIDTH, YEAR_PICTURE_HEIGHT);
  back.addColorStop(0, '#0b0e13');
  back.addColorStop(0.55, '#0f1a33');
  back.addColorStop(1, '#16295a');
  ctx.fillStyle = back;
  ctx.fillRect(0, 0, YEAR_PICTURE_WIDTH, YEAR_PICTURE_HEIGHT);
  ctx.globalAlpha = 0.12;
  ctx.fillStyle = ACCENT;
  slanted(ctx, 720, 0, 180, YEAR_PICTURE_HEIGHT);
  ctx.fill();
  ctx.globalAlpha = 0.07;
  ctx.fillStyle = '#ffffff';
  slanted(ctx, 940, 0, 40, YEAR_PICTURE_HEIGHT);
  ctx.fill();
  ctx.globalAlpha = 1;

  // CS:GO in white, PROJECT in blue.
  ctx.font = `900 46px ${FACE}`;
  spacing(ctx, '3px');
  ctx.fillStyle = TEXT;
  ctx.fillText('CS:GO', LEFT, 120);
  const firstWidth = ctx.measureText('CS:GO').width;
  ctx.fillStyle = ACCENT;
  ctx.fillText('PROJECT', LEFT + firstWidth + 14, 120);
  spacing(ctx, '0px');

  // The title on a slanted blue slab.
  const here = card.card === 'here';
  const title = here ? t('yr.pic.here') : t('yr.pic.title');
  ctx.font = `900 96px ${FACE}`;
  const titleWidth = Math.min(ctx.measureText(title).width, RIGHT - LEFT - 120);
  const slab = ctx.createLinearGradient(0, 0, LEFT + titleWidth + 120, 0);
  slab.addColorStop(0, ACCENT_DEEP);
  slab.addColorStop(1, ACCENT);
  ctx.fillStyle = slab;
  slanted(ctx, -200, 170, LEFT + titleWidth + 260, 140);
  ctx.fill();
  ctx.fillStyle = '#ffffff';
  fitted(ctx, title, LEFT, 272, RIGHT - LEFT - 120, 96, 900, 56);

  let y = 400;
  if (options.name.trim()) {
    ctx.fillStyle = TEXT;
    fitted(ctx, options.name.trim(), LEFT, y, RIGHT - LEFT, 64, 900, 30);
    y += 40;
  }

  if (here) {
    // "First match: 4 September 2026, on Mirage."
    y += 60;
    ctx.fillStyle = SOFT;
    const line = t('yr.pic.hereLine')
      .replace('{date}', card.first ? yearDate(card.first[0], options.locale) : '')
      .replace('{map}', card.first ? mapTitle(card.first[1]) : '');
    fitted(ctx, line, LEFT, y, RIGHT - LEFT, 40, 600, 24);
    y += 50;
  } else {
    // The big number, and the wins under it.
    y += 150;
    ctx.fillStyle = '#ffffff';
    fitted(ctx, countWords(t, 'yr.pic.matches', card.matches ?? 0, options.locale), LEFT, y, RIGHT - LEFT, 150, 900, 70);
    if (typeof card.won === 'number' && card.won > 0) {
      y += 70;
      ctx.fillStyle = ACCENT;
      fitted(ctx, t('yr.pic.won').replace('{n}', String(card.won)), LEFT, y, RIGHT - LEFT, 54, 600, 30);
    }
    y += 30;
  }

  // The boxes, two to a row.
  const boxes = yearBoxes(card, t, options.locale);
  const gap = 30;
  const boxWidth = (RIGHT - LEFT - gap) / 2;
  const boxHeight = 210;
  const top = Math.max(y + 30, 720);
  boxes.forEach((box, index) => {
    const x = LEFT + (index % 2) * (boxWidth + gap);
    const boxTop = top + Math.floor(index / 2) * (boxHeight + gap);
    ctx.fillStyle = 'rgba(11, 14, 19, 0.55)';
    ctx.strokeStyle = 'rgba(78, 130, 255, 0.45)';
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.rect(x, boxTop, boxWidth, boxHeight);
    ctx.fill();
    ctx.stroke();
    ctx.fillStyle = ACCENT;
    slanted(ctx, x + 24, boxTop + 30, 8, 36);
    ctx.fill();
    ctx.fillStyle = SOFT;
    spacing(ctx, '2px');
    fitted(ctx, box.title.toUpperCase(), x + 52, boxTop + 60, boxWidth - 76, 28, 600, 18);
    spacing(ctx, '0px');
    ctx.fillStyle = '#ffffff';
    fitted(ctx, box.value, x + 28, boxTop + 135, boxWidth - 56, 62, 900, 28);
    if (box.sub) {
      ctx.fillStyle = SOFT;
      fitted(ctx, box.sub, x + 28, boxTop + 182, boxWidth - 56, 30, 600, 18);
    }
  });

  // The friend code, when they asked for it.
  if (options.friendCode.trim()) {
    ctx.fillStyle = TEXT;
    fitted(
      ctx,
      t('yr.pic.code').replace('{code}', options.friendCode.trim()),
      LEFT,
      YEAR_PICTURE_HEIGHT - 120,
      RIGHT - LEFT,
      36,
      600,
      22,
    );
  }

  // Bottom left: which matches and when. Bottom right: the line.
  ctx.fillStyle = SOFT;
  const range = t(card.kind === 'wingman' ? 'yr.pic.rangeWingman' : 'yr.pic.range5v5')
    .replace('{first}', yearDate(options.from, options.locale))
    .replace('{last}', yearDate(options.to, options.locale));
  // The two share one line: the tag keeps its own width (up to 380), the
  // dates get the rest, so a long language never runs one into the other.
  ctx.font = `600 28px ${FACE}`;
  const tagWidth = Math.min(380, ctx.measureText(t('yr.pic.tag')).width);
  fitted(ctx, range, LEFT, YEAR_PICTURE_HEIGHT - 60, RIGHT - LEFT - tagWidth - 32, 26, 600, 16);
  ctx.fillStyle = ACCENT;
  ctx.textAlign = 'right';
  fitted(ctx, t('yr.pic.tag'), RIGHT, YEAR_PICTURE_HEIGHT - 60, 380, 28, 600, 16);
  ctx.textAlign = 'left';
  return canvas;
}

/**
 * Which picture Save and Copy make (year recap, 24 Dec 2026). 'cards' is the
 * new one in the look of the approved recap cards; 'passed' is the picture
 * that passed review, kept as it was. Set this back to 'passed' if
 * the new one is not wanted.
 */
export const YEAR_PICTURE_LOOK: 'cards' | 'passed' = 'cards';

/** The picture in the chosen look. */
export function drawChosenYearPicture(card: YearCard, options: YearPictureOptions): Promise<HTMLCanvasElement | null> {
  return YEAR_PICTURE_LOOK === 'cards' ? drawYearCardsPicture(card, options) : drawYearPicture(card, options);
}

// The approved recap cards' colours (example cards, page files).
const CARD_BACK = '#0b1020';
const CARD_TEXT = '#f4f7ff';
const CARD_SOFT = '#b6c3e0';
const CARD_FAINT = '#93a3c6';
const CARD_BLUE = '#3d9bff';
const CARD_BRAND_BLUE = '#0a84ff';
const CARD_LINE = '#2a3a63';
/** Russian names and words come from Sofia Sans: Fraunces has no Russian letters. */
const CARD_FACE = "'Fraunces Soft', 'Sofia Sans', 'Segoe UI', 'Microsoft YaHei', 'Malgun Gothic', sans-serif";

function cardText(
  ctx: CanvasRenderingContext2D,
  text: string,
  x: number,
  y: number,
  maxWidth: number,
  size: number,
  weight: number,
  min: number,
) {
  let at = size;
  ctx.font = `${weight} ${at}px ${CARD_FACE}`;
  const width = ctx.measureText(text).width;
  if (width > maxWidth) {
    at = Math.max(min, Math.floor((size * maxWidth) / width));
    ctx.font = `${weight} ${at}px ${CARD_FACE}`;
  }
  ctx.fillText(text, x, y, maxWidth);
}

function loadLogo(): Promise<HTMLImageElement | null> {
  return new Promise((resolve) => {
    const image = new Image();
    image.onload = () => resolve(image);
    image.onerror = () => resolve(null);
    image.src = SMALL_LOGO_URL;
  });
}

/**
 * The share picture in the look of the approved recap cards: the dark blue,
 * the logo with CS:GO over PROJECT, one very big line, the figures as
 * ruled rows, and "CS:GO if development never stopped" at the foot.
 */
export async function drawYearCardsPicture(card: YearCard, options: YearPictureOptions): Promise<HTMLCanvasElement | null> {
  let logo: HTMLImageElement | null = null;
  try {
    [logo] = await Promise.all([
      loadLogo(),
      document.fonts.load(`800 100px ${CARD_FACE}`),
      document.fonts.load(`500 40px ${CARD_FACE}`),
    ]);
  } catch {
    // The fallback faces still draw the card.
  }
  const { t } = options;
  const canvas = document.createElement('canvas');
  canvas.width = YEAR_PICTURE_WIDTH;
  canvas.height = YEAR_PICTURE_HEIGHT;
  const ctx = canvas.getContext('2d');
  if (!ctx) return null;
  ctx.textBaseline = 'alphabetic';
  ctx.direction = options.rtl ? 'rtl' : 'ltr';
  ctx.textAlign = 'left';
  const width = RIGHT - LEFT;

  ctx.fillStyle = CARD_BACK;
  ctx.fillRect(0, 0, YEAR_PICTURE_WIDTH, YEAR_PICTURE_HEIGHT);

  // The logo, then CS:GO in white over PROJECT in blue.
  let brandX = LEFT;
  if (logo) {
    ctx.drawImage(logo, LEFT, 80, 66, 66);
    brandX = LEFT + 86;
  }
  ctx.font = `800 36px ${CARD_FACE}`;
  spacing(ctx, '1px');
  ctx.fillStyle = CARD_TEXT;
  ctx.fillText('CS:GO', brandX, 108);
  ctx.fillStyle = CARD_BRAND_BLUE;
  ctx.fillText('PROJECT', brandX, 146);
  spacing(ctx, '0px');

  const here = card.card === 'here';
  let y = 300;
  ctx.fillStyle = CARD_SOFT;
  cardText(ctx, t('yr.pic.title'), LEFT, y, width, 46, 500, 28);
  if (options.name.trim()) {
    y += 76;
    ctx.fillStyle = CARD_TEXT;
    cardText(ctx, options.name.trim(), LEFT, y, width, 60, 800, 30);
  }

  // The one very big line.
  y += 190;
  ctx.fillStyle = CARD_TEXT;
  if (here) {
    cardText(ctx, t('yr.pic.here'), LEFT, y, width, 120, 800, 56);
  } else {
    cardText(ctx, countWords(t, 'yr.pic.matches', card.matches ?? 0, options.locale), LEFT, y, width, 170, 800, 70);
    if (typeof card.won === 'number' && card.won > 0) {
      y += 80;
      ctx.fillStyle = CARD_BLUE;
      cardText(ctx, t('yr.pic.won').replace('{n}', String(card.won)), LEFT, y, width, 56, 700, 30);
    }
  }

  // The figures as ruled rows, from the bottom up so they always fit.
  const boxes = yearBoxes(card, t, options.locale).slice(0, 4);
  const rowHeight = 104;
  const bottom = YEAR_PICTURE_HEIGHT - 80 - 60 - (options.friendCode.trim() ? 60 : 0);
  const top = Math.max(y + 50, bottom - boxes.length * rowHeight);
  boxes.forEach((box, index) => {
    const rowTop = top + index * rowHeight;
    ctx.fillStyle = CARD_LINE;
    ctx.fillRect(LEFT, rowTop, width, 2);
    ctx.textAlign = 'left';
    ctx.fillStyle = CARD_SOFT;
    cardText(ctx, box.title, LEFT, rowTop + 46, width * 0.42, 32, 500, 18);
    if (box.sub) {
      ctx.fillStyle = CARD_FAINT;
      cardText(ctx, box.sub, LEFT, rowTop + 84, width * 0.42, 24, 500, 15);
    }
    ctx.textAlign = 'right';
    ctx.fillStyle = '#ffffff';
    cardText(ctx, box.value, RIGHT, rowTop + 70, width * 0.55, 58, 800, 26);
    ctx.textAlign = 'left';
  });

  // The friend code, when they asked for it.
  if (options.friendCode.trim()) {
    ctx.fillStyle = CARD_TEXT;
    cardText(
      ctx,
      t('yr.pic.code').replace('{code}', options.friendCode.trim()),
      LEFT,
      YEAR_PICTURE_HEIGHT - 150,
      width,
      36,
      600,
      22,
    );
  }

  // Bottom left: which matches and when. Bottom right: the line.
  const range = t(card.kind === 'wingman' ? 'yr.pic.rangeWingman' : 'yr.pic.range5v5')
    .replace('{first}', yearDate(options.from, options.locale))
    .replace('{last}', yearDate(options.to, options.locale));
  ctx.font = `700 28px ${CARD_FACE}`;
  const tagWidth = Math.min(460, ctx.measureText(t('yr.pic.tag2')).width);
  ctx.fillStyle = CARD_FAINT;
  cardText(ctx, range, LEFT, YEAR_PICTURE_HEIGHT - 80, width - tagWidth - 32, 24, 500, 15);
  ctx.fillStyle = CARD_BLUE;
  ctx.textAlign = 'right';
  cardText(ctx, t('yr.pic.tag2'), RIGHT, YEAR_PICTURE_HEIGHT - 80, 460, 28, 700, 16);
  ctx.textAlign = 'left';
  return canvas;
}

/** A canvas as PNG base64, without the "data:" front. */
export function pictureBase64(canvas: HTMLCanvasElement): string {
  const url = canvas.toDataURL('image/png');
  const comma = url.indexOf(',');
  return comma < 0 ? '' : url.slice(comma + 1);
}
