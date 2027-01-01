import { useEffect, useState } from 'react';

/**
 * A skin's or sticker's picture: Steam's own address from the database first,
 * then the launcher's own picture of the same item if that one will not load.
 */
export function SkinPicture({
  picture,
  artKey,
  images,
  request,
  className,
  name = '',
}: {
  picture: string;
  artKey: string;
  images: ReadonlyMap<string, string>;
  request: (keys: string[]) => void;
  className: string;
  name?: string;
}) {
  const [broken, setBroken] = useState(false);
  useEffect(() => setBroken(false), [picture]);
  const own = picture === '' || broken;
  useEffect(() => {
    if (own) request([artKey]);
  }, [own, artKey, request]);
  const source = own ? images.get(artKey) : picture;
  if (!source) return <span className={className} title={name || undefined} />;
  return (
    <img
      className={className}
      src={source}
      alt={name}
      title={name || undefined}
      decoding="async"
      draggable={false}
      onError={() => setBroken(true)}
    />
  );
}
