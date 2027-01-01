// A letter in place of a picture.

import './Monogram.css';

interface MonogramProps {
  name: string;
  tone?: 'accent' | 'secondary';
  size?: 'sm' | 'md' | 'lg';
}

/**
 * A letter, not an avatar -- the launcher has no avatar URL for the page.
 *
 * Was defined inside Friends.tsx. The profile page needs the same mark for the
 * same players, and two implementations of "how a player is depicted when we
 * have no picture" is exactly the drift this migration keeps finding.
 */
export function Monogram({ name, tone = 'accent', size = 'md' }: MonogramProps) {
  const letter = (name.trim()[0] ?? '?').toUpperCase();
  return (
    <span className={`monogram monogram--${tone} monogram--${size}`} aria-hidden="true">
      {letter}
    </span>
  );
}
