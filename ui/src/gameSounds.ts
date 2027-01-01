// The game's own menu sounds in the launcher (20 Oct 2026).
//
// CS:GO's menu is not silent: a tile ticks when the pointer crosses it, a
// button clicks, a case reveal rings in its grade's key, a contract types as
// it fills. Those sounds are what make the game's menu feel like the game,
// and they are the player's own -- the launcher reads them out of the
// player's install (sound/play-game) and ships none of Valve's files.
//
// Everything here is fire-and-forget. A sound can never break a page: no
// game path, an older launcher, a file the install lacks, all end in
// silence. The launcher's own master switch and volume (Settings > Sound)
// gate these natively; the "menu sounds" switch below is a second, finer
// switch for just these, kept in this browser profile.
import { bridge } from './bridge/bridge';
import { rarityClass } from './components/ItemCard';

export type GameSoundId =
  | 'tile-hover' | 'nav-hover' | 'press' | 'tab' | 'select' | 'dialog' | 'new-item' | 'unlock' | 'reel-tick'
  | 'reveal-milspec' | 'reveal-restricted' | 'reveal-classified' | 'reveal-covert'
  | 'drop-consumer' | 'drop-industrial' | 'drop-milspec' | 'drop-restricted' | 'drop-classified' | 'drop-covert'
  | 'contract-seal'
  | 'contract-type-1' | 'contract-type-2' | 'contract-type-3' | 'contract-type-4' | 'contract-type-5'
  | 'contract-type-6' | 'contract-type-7' | 'contract-type-8' | 'contract-type-9' | 'contract-type-10';

const STORAGE_KEY = 'cs.menuSounds';

let enabled: boolean | null = null;
const listeners = new Set<(on: boolean) => void>();

export function menuSoundsEnabled(): boolean {
  if (enabled !== null) return enabled;
  enabled = true;
  try {
    enabled = window.localStorage.getItem(STORAGE_KEY) !== 'off';
  } catch {
    // No storage: on, as the default.
  }
  return enabled;
}

export function setMenuSoundsEnabled(on: boolean): void {
  enabled = on;
  try {
    window.localStorage.setItem(STORAGE_KEY, on ? 'on' : 'off');
  } catch {
    // Still applies until the launcher closes.
  }
  for (const listener of listeners) listener(on);
}

export function onMenuSoundsChange(listener: (on: boolean) => void): () => void {
  listeners.add(listener);
  return () => {
    listeners.delete(listener);
  };
}

// The shortest gap between two plays of one sound. MCI restarts a clip "from
// 0", so a sound asked for again while it plays is cut and restarted; below
// these gaps that reads as a buzz rather than as separate ticks.
const MIN_GAP_MS: Partial<Record<GameSoundId, number>> = {
  'tile-hover': 45,
  'nav-hover': 45,
  'reel-tick': 55,
};
const DEFAULT_GAP_MS = 30;
const lastPlayed = new Map<GameSoundId, number>();

// When the launcher says it cannot play these at all (no game path, no
// pak01), stop asking for a while instead of sending a command per hover.
const QUIET_AFTER_FAILURE_MS = 30_000;
let quietUntil = 0;

// Plays one of the game's own sounds.
export function playGameSound(id: GameSoundId): void {
  if (!menuSoundsEnabled()) return;
  const now = performance.now();
  if (now < quietUntil) return;
  const last = lastPlayed.get(id);
  if (last !== undefined && now - last < (MIN_GAP_MS[id] ?? DEFAULT_GAP_MS)) return;
  lastPlayed.set(id, now);
  bridge
    .invoke('sound/play-game', { id })
    .then((result) => {
      // A single missing file is not a reason to silence the rest; a missing
      // install is. The launcher names the second case by these reasons.
      if (
        !result.played &&
        result.reason &&
        !result.reason.startsWith('The game has no') &&
        !result.reason.startsWith('Unknown sound')
      ) {
        quietUntil = performance.now() + QUIET_AFTER_FAILURE_MS;
      }
    })
    .catch(() => {
      // An older launcher without the command, or the bridge not up yet.
      quietUntil = performance.now() + QUIET_AFTER_FAILURE_MS;
    });
}

const GRADE_ORDER = ['consumer', 'industrial', 'milspec', 'restricted', 'classified', 'covert', 'contraband', 'gold'];

/** The highest grade in a set of rarity names, as rarityClass spells it. */
export function bestGrade(rarities: Iterable<string>): string | null {
  let best = -1;
  for (const rarity of rarities) best = Math.max(best, GRADE_ORDER.indexOf(rarityClass(rarity)));
  return best < 0 ? null : (GRADE_ORDER[best] ?? null);
}

/**
 * The case-reveal sting for a grade. Panorama plays them one step "up" from
 * their file names, and has nothing below Mil-Spec or above Covert: knives
 * and gloves (contraband / gold here) ring as Covert, as they do in game.
 */
export function revealSound(rarity: string): GameSoundId {
  switch (rarityClass(rarity)) {
    case 'restricted': return 'reveal-restricted';
    case 'classified': return 'reveal-classified';
    case 'covert':
    case 'contraband':
    case 'gold': return 'reveal-covert';
    default: return 'reveal-milspec';
  }
}

/** The end-of-match drop sound for a grade. */
export function dropSound(rarity: string): GameSoundId {
  switch (rarityClass(rarity)) {
    case 'industrial': return 'drop-industrial';
    case 'milspec': return 'drop-milspec';
    case 'restricted': return 'drop-restricted';
    case 'classified': return 'drop-classified';
    case 'covert':
    case 'contraband':
    case 'gold': return 'drop-covert';
    default: return 'drop-consumer';
  }
}

/** The contract's typing as its Nth input goes in (1-10). */
export function contractTypeSound(count: number): GameSoundId {
  const n = Math.min(10, Math.max(1, Math.round(count)));
  return `contract-type-${n}` as GameSoundId;
}

/**
 * The sounds every page gets without asking: installed once, on the
 * document, so no page has to remember them.
 *
 *   - pointer onto an item tile         -> the tile rollover
 *   - pointer onto a sidebar row        -> the main-menu rollover
 *   - a button / tab is pressed         -> the press / tab select
 *   - an item tile is clicked           -> the inventory select
 *   - a dialog opens                    -> the popup reveal, keyed off the
 *     shared cs-dialog-in animation, so every dialog using the frame gets it
 *     and nothing else does.
 *
 * Anything inside [data-game-sound="off"] is left alone entirely. Tiles
 * inside [data-game-sound="contract"] still tick on hover but do not click
 * when picked: the trade-up contract plays its typing instead. Inside
 * [data-game-sound="quiet"] a dialog opens without the popup sound (the
 * quick open's screens), and tiles still tick on hover.
 */
let installed = false;
// Gives buttons and cards the game's menu sounds.
export function installMenuSounds(): void {
  if (installed || typeof document === 'undefined') return;
  installed = true;

  let lastHover: Element | null = null;
  document.addEventListener(
    'pointerover',
    (event) => {
      if (event.pointerType === 'touch') return;
      const target = event.target as Element | null;
      const hit = target?.closest?.('.card, .nav-row') ?? null;
      if (hit === lastHover) return;
      lastHover = hit;
      if (!hit || hit.closest('[data-game-sound="off"]')) return;
      if (hit.matches('.nav-row')) {
        if (!hit.matches('.nav-row--active')) playGameSound('nav-hover');
      } else {
        playGameSound('tile-hover');
      }
    },
    { passive: true },
  );

  document.addEventListener(
    'click',
    (event) => {
      const target = event.target as Element | null;
      if (!target?.closest || target.closest('[data-game-sound="off"]')) return;
      const control = target.closest('button, [role="tab"], .card');
      if (!control || control.matches(':disabled, [aria-disabled="true"]')) return;
      if (control.matches('[role="tab"]')) playGameSound('tab');
      else if (control.matches('.card')) {
        if (!control.closest('[data-game-sound="contract"]')) playGameSound('select');
      }
      else if (control.closest('.card')) return; // a tile's own lock / inspect buttons stay quiet
      else playGameSound('press');
    },
    { passive: true, capture: true },
  );

  document.addEventListener('animationstart', (event) => {
    if (event.animationName !== 'cs-dialog-in') return;
    const target = event.target as Element | null;
    if (target?.closest?.('[data-game-sound="off"], [data-game-sound="quiet"]')) return;
    playGameSound('dialog');
  });
}
