/**
 * The launcher's small glyphs, drawn rather than typed (20 Oct 2026).
 *
 * These replace the emoji the item cards used to carry (padlocks, the
 * no-entry sign, the parcel, the medals): emoji render in the system's
 * colour font, at a size and weight the launcher does not control, and look
 * different on every Windows build. These are solid 16-unit glyphs in the
 * spirit of the game's own Panorama icons -- filled, geometric, no outlines
 * thinner than 2 units -- drawn in currentColor so the surrounding rule picks
 * the colour. Decorative by default; pass `label` when the icon is the only
 * thing that says what a control is.
 */
import type { ReactElement } from 'react';

export type IconName =
  | 'lock' | 'unlock' | 'no-trade' | 'storage' | 'medal' | 'medal-broken' | 'check' | 'inspect' | 'star' | 'chevron' | 'mouse' | 'pencil';

const PATHS: Record<IconName, ReactElement> = {
  lock: (
    <>
      <path d="M4.5 7V5a3.5 3.5 0 0 1 7 0v2" fill="none" stroke="currentColor" strokeWidth="2" />
      <rect x="2.5" y="7" width="11" height="8" rx="1.5" fill="currentColor" />
    </>
  ),
  unlock: (
    <>
      <path d="M4.5 7V5a3.5 3.5 0 0 1 6.6-1.6" fill="none" stroke="currentColor" strokeWidth="2" />
      <rect x="2.5" y="7" width="11" height="8" rx="1.5" fill="currentColor" />
    </>
  ),
  'no-trade': (
    <>
      <circle cx="8" cy="8" r="6" fill="none" stroke="currentColor" strokeWidth="2" />
      <path d="M3.8 12.2 12.2 3.8" stroke="currentColor" strokeWidth="2" />
    </>
  ),
  storage: (
    <>
      <path d="M1.5 4.5 8 1.5l6.5 3v7L8 14.5l-6.5-3z" fill="currentColor" />
      <path d="M1.5 4.5 8 7.5l6.5-3M8 7.5v7" fill="none" style={{ stroke: 'var(--bg-secondary)' }} strokeWidth="1.2" />
    </>
  ),
  medal: (
    <>
      <path d="M4 1h3l1 4-2.5 1zM12 1H9L8 5l2.5 1z" fill="currentColor" />
      <circle cx="8" cy="10.5" r="4.5" fill="currentColor" />
    </>
  ),
  // 8 Nov 2026: the highest float medal. The same medal, split down the
  // middle by a jagged crack with the two halves pushed apart, a chip out of
  // one side and hairline cracks across both, so it reads as broken at a
  // glance next to the whole one.
  'medal-broken': (
    <>
      <path d="M4 1h3l1 4-2.5 1zM12 1H9L8 5l2.5 1z" fill="currentColor" />
      <path d="M7.55 6A4.5 4.5 0 0 0 7.55 15L7.95 13.4 6.95 11.6 8.15 9.6 6.75 8z" fill="currentColor" />
      <path d="M8.45 6 7.65 8 9.05 9.6 7.85 11.6 8.85 13.4 8.45 15A4.5 4.5 0 0 0 11.2 13.7L10.2 12.6 11.9 11.4 12.5 9.6A4.5 4.5 0 0 0 8.45 6z" fill="currentColor" />
      <path d="M4.4 9.2 6 10.3M5 13.1l1.3-.9M10.6 7.6l-.8 1.6M10.9 12.9l-.9-1" fill="none" stroke="rgba(0,0,0,0.55)" strokeWidth="0.6" strokeLinecap="round" />
    </>
  ),
  check: <path d="m2.5 8.5 3.5 3.5 7.5-8" fill="none" stroke="currentColor" strokeWidth="2.4" />,
  inspect: (
    <>
      <path d="M8 1.5 14 5v6l-6 3.5L2 11V5z" fill="none" stroke="currentColor" strokeWidth="1.8" strokeLinejoin="round" />
      <path d="M2 5l6 3.5L14 5M8 8.5v6" fill="none" stroke="currentColor" strokeWidth="1.8" strokeLinejoin="round" />
    </>
  ),
  star: <path d="m8 1 2.1 4.4 4.9.6-3.6 3.4.9 4.8L8 11.9 3.7 14.2l.9-4.8L1 6l4.9-.6z" fill="currentColor" />,
  chevron: <path d="m6 3 5 5-5 5" fill="none" stroke="currentColor" strokeWidth="2" />,
  // 30 Nov 2026: rename (the Loadout page's three loadouts). A solid pencil
  // lying on its diagonal, with a cut where the tip meets the barrel.
  pencil: (
    <>
      <path d="M11.3 1.7 14.3 4.7 5.6 13.4 1.7 14.3 2.6 10.4z" fill="currentColor" />
      <path d="M9.4 3.6l3 3" fill="none" style={{ stroke: 'var(--bg-secondary)' }} strokeWidth="1.2" />
    </>
  ),
  // A mouse with its RIGHT button filled: the inventory's drag-select hint.
  mouse: (
    <>
      <rect x="3.5" y="1.5" width="9" height="13" rx="4.5" fill="none" stroke="currentColor" strokeWidth="1.6" />
      <path d="M8 1.5h0.5a4 4 0 0 1 4 4V7H8z" fill="currentColor" />
      <path d="M8 1.5V7H3.5" fill="none" stroke="currentColor" strokeWidth="1.4" />
    </>
  ),
};

export function Icon({ name, label, size = 16, className }: {
  name: IconName;
  label?: string;
  size?: number;
  className?: string;
}) {
  return (
    <svg
      className={className ? `icon ${className}` : 'icon'}
      width={size}
      height={size}
      viewBox="0 0 16 16"
      role={label ? 'img' : undefined}
      aria-label={label}
      aria-hidden={label ? undefined : true}
      focusable="false"
    >
      {PATHS[name]}
    </svg>
  );
}
