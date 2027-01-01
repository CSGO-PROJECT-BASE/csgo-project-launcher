// The volume the player last chose in a clip player, kept between clips and
// between runs of the launcher (7 Oct 2026).
//
// Each clip gets a new <video>, and a new one always starts at full volume,
// so picking another clip threw the player's choice away. Both clip players
// (the Clips page and the bar above a match's scoreboard) share this.
import type { SyntheticEvent } from 'react';

const STORAGE_KEY = 'cs.clipVolume';

interface Remembered {
  volume: number;
  muted: boolean;
}

let current: Remembered | null = null;

function remembered(): Remembered {
  if (current) return current;
  let value: Remembered = { volume: 1, muted: false };
  try {
    const raw = window.localStorage.getItem(STORAGE_KEY);
    if (raw) {
      const saved = JSON.parse(raw) as Partial<Remembered>;
      const volume = Number(saved.volume);
      if (Number.isFinite(volume)) {
        value = { volume: Math.min(1, Math.max(0, volume)), muted: saved.muted === true };
      }
    }
  } catch {
    // No storage, or something else was saved there: full volume, as before.
  }
  current = value;
  return value;
}

/** Give this to a clip's <video> as `ref`: it starts at the remembered volume. */
export function applyClipVolume(video: HTMLVideoElement | null): void {
  if (!video) return;
  const { volume, muted } = remembered();
  video.volume = volume;
  video.muted = muted;
}

/** Give this to a clip's <video> as `onVolumeChange`: it remembers the player's choice. */
export function rememberClipVolume(event: SyntheticEvent<HTMLVideoElement>): void {
  const video = event.currentTarget;
  const before = remembered();
  if (before.volume === video.volume && before.muted === video.muted) return;
  current = { volume: video.volume, muted: video.muted };
  try {
    window.localStorage.setItem(STORAGE_KEY, JSON.stringify(current));
  } catch {
    // Still remembered until the launcher closes.
  }
}
