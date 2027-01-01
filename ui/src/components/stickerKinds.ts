/**
 * What kind of sticker a name is, for the sticker studio's filters
 * (20 Dec 2026). Kept apart from the page so it can be tested without a gun on
 * screen (tools/studio_history_tests.mjs).
 *
 * A name says nearly all of it: "Sticker | ropz (Foil) | Austin 2025" is a
 * foil one from a tournament. Whether a tournament sticker is a team's or a
 * player's is not in the name, so the teams and organisers are listed here,
 * taken from the game's own sticker list. A NEW team has to be added, or its
 * stickers count as a player's.
 */

export const STICKER_KINDS = ['foil', 'holo', 'gold', 'glitter', 'team', 'player'] as const;
export type StickerKind = (typeof STICKER_KINDS)[number];

/** The kinds that are a finish, as the game writes them in a name: the shop can be searched for these. */
export const FINISHES: readonly StickerKind[] = ['foil', 'holo', 'gold', 'glitter'];

const TEAMS: ReadonlySet<string> = new Set([
  '00 nation', '100 thieves', '3dmax', '9ine', '9z team', 'amkal esports', 'apeks', 'astralis', 'aurora', 'avangar',
  'b8', 'bad news eagles', 'betboom', 'big', 'blast.tv', 'bravado gaming', 'chinggis warriors', 'clan-mystik',
  'cloud9', 'cloud9 g2a', 'complexity gaming', 'copenhagen flames', 'copenhagen wolves', 'counter logic gaming',
  'cr4zy', 'dat team', 'dreameaters', 'dreamhack', 'ecstatic', 'eleague', 'ence', 'entropiq', 'epsilon esports',
  'esc gaming', 'esl', 'esl one', 'esl skull', 'esl wolf', 'eternal fire', 'evil geniuses', 'faceit', 'falcons',
  'faze clan', 'flash gaming', 'flipsid3 tactics', 'fluxo', 'flyquest', 'fnatic', 'forze esports', 'furia', 'fut',
  'g2 esports', 'gaimin gladiators', 'gambit', 'gambit esports', 'gambit gaming', 'gamerlegion', 'godsent',
  'gold esl skull', 'gold esl wolf', 'grayhound gaming', 'hellraisers', 'heroic', 'ibuypower', 'iem', 'ihc esports',
  'immortals', 'imperial esports', 'into the breach', 'intz e-sports club', 'keyd stars', 'koi', 'legacy',
  'lgb esports', 'london conspiracy', 'luminosity gaming', 'lynn vision', 'm80', 'metizport', 'mibr',
  'misfits gaming', 'mlg', 'monte', 'mousesports', 'mouz', 'movistar riders', 'mts gamegod wolf', 'myxmg',
  'natus vincere', 'nemiga', 'ninjas in pyjamas', 'north', 'nrg', 'og', 'optic gaming', 'outsiders', 'pain gaming',
  'parivision', 'passion ua', 'penta sports', 'perfect world', 'pgl', 'planetkey dynamics', 'quantum bellator fire',
  'rare atom', 'reason gaming', 'red canids', 'renegades', 'rogue', 'saw', 'sharks esports', 'sinners', 'sk gaming',
  'space soldiers', 'splyce', 'sprout esports', 'starladder', 'syman gaming', 'team dignitas', 'team ebettle',
  'team envyus', 'team immunity', 'team kinguin', 'team ldlc.com', 'team liquid', 'team solomid', 'team spirit',
  'the huns', 'the mongolz', 'thunderdownunder', 'titan', 'tsm kinguin', 'tyloo', 'vega squadron', 'vexed gaming',
  'vici gaming', 'virtus.pro', 'vitality', 'vox eminor', 'wildcard', 'winstrike team',
]);

const NAME = /^(?:Sticker \| )?(.*?)(?: \(([^)]*)\))?(?: \| ([^|]*\b20\d\d))?$/;

/** Every kind the sticker is: none, or a finish, or a team's or a player's, or both. */
export function kindsOf(name: string): readonly StickerKind[] {
  const [, who = '', finish = '', event] = NAME.exec(name) ?? [];
  const kinds: StickerKind[] = [];
  for (const word of finish.toLowerCase().split(/,\s*/)) {
    const kind = FINISHES.find((known) => known === word);
    if (kind) kinds.push(kind);
  }
  if (event) kinds.push(TEAMS.has(who.trim().toLowerCase()) ? 'team' : 'player');
  return kinds;
}

export type StickerSort = 'recent' | 'name' | 'priceDesc' | 'priceAsc';

/** Sorted the way the player asked; 'recent' is the order they came in. A sticker with no price yet goes last. */
export function sortStickers<T extends { name: string; priceCents: number }>(list: readonly T[], sort: StickerSort): T[] {
  if (sort === 'recent') return [...list];
  const byName = (a: T, b: T) => a.name.localeCompare(b.name, 'en', { numeric: true });
  if (sort === 'name') return [...list].sort(byName);
  const way = sort === 'priceAsc' ? 1 : -1;
  return [...list].sort((a, b) => {
    if ((a.priceCents > 0) !== (b.priceCents > 0)) return a.priceCents > 0 ? -1 : 1;
    return (a.priceCents - b.priceCents) * way || byName(a, b);
  });
}

/** What the shop is asked for: the words typed and the finish picked. Empty asks for nothing. */
export function shopQuery(typed: string, kind: StickerKind | null): string {
  const words = typed.trim();
  const finish = kind && FINISHES.includes(kind) && !words.toLowerCase().includes(kind) ? kind : '';
  return `${words} ${finish}`.trim();
}

/**
 * Which places share a spot: places whose middles are nearer than `near` halves
 * of a sticker cover each other, and only the top one can be seen. Gives every
 * place in such a pile the whole pile, lowest first.
 */
export function pilesOf(
  places: readonly { slot: number; centre: readonly [number, number, number]; half: number }[],
  near = 0.5,
): Map<number, readonly number[]> {
  const piles = new Map<number, number[]>();
  for (const a of places) {
    for (const b of places) {
      if (b.slot <= a.slot) continue;
      const apart = Math.hypot(a.centre[0] - b.centre[0], a.centre[1] - b.centre[1], a.centre[2] - b.centre[2]);
      if (apart >= near * Math.min(a.half, b.half)) continue;
      const one = piles.get(a.slot) ?? [a.slot];
      const other = piles.get(b.slot) ?? [b.slot];
      const whole = [...new Set([...one, ...other])].sort((x, y) => x - y);
      for (const slot of whole) piles.set(slot, whole);
    }
  }
  return piles;
}
