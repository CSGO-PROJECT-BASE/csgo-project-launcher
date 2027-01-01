// A player's picture.

import { createContext, useContext, useEffect } from 'react';

import { Monogram } from './Monogram';
import './Avatar.css';

interface AvatarSource {
  avatars: Map<string, string>;
  request: (steamIds: readonly string[]) => void;
}

/**
 * Avatars are resolved once for the whole app, not once per list.
 *
 * A player appears in the friends roster, the party rail, a ladder row and a
 * trade at the same time. Four hooks would be four caches and, for a launcher
 * with no Steam Web API key, four requests to Steam for the same face.
 */
export const AvatarContext = createContext<AvatarSource>({
  avatars: new Map(),
  request: () => {},
});

interface AvatarProps {
  steamId: string;
  persona: string;
  size?: 'sm' | 'md' | 'lg';
  tone?: 'accent' | 'secondary';
}

/**
 * A player's Steam avatar, falling back to their monogram.
 *
 * The monogram is not a loading state -- it is the answer for a player whose
 * profile is private or who has never set an avatar, and the launcher
 * remembers that answer. So there is no spinner and no flash: the letter is
 * shown, and the picture replaces it if there turns out to be one.
 */
export function Avatar({ steamId, persona, size = 'md', tone = 'accent' }: AvatarProps) {
  const { avatars, request } = useContext(AvatarContext);

  useEffect(() => {
    if (steamId) request([steamId]);
  }, [steamId, request]);

  const url = steamId ? avatars.get(steamId) : undefined;
  if (!url) {
    return <Monogram name={persona || steamId} size={size} tone={tone} />;
  }
  return (
    <img
      className={`avatar avatar--${size}`}
      src={url}
      alt=""
      aria-hidden="true"
      loading="lazy"
    />
  );
}
