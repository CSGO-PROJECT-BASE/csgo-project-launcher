import { useI18n } from '../i18n/i18n';

/**
 * The sticker studio's strip under the gun (20 Dec 2026): every sticker place
 * of the gun in one row, always all in sight. "Everything on the right is
 * cluttered and u cant easily navigate it": what is on the gun used to be a
 * list on the right, which pushed the stickers to pick out of sight.
 */
export interface StudioPlace {
  slot: number;
  /** On the gun and staying, on the gun and coming off, put on here, nothing there, or not usable on standard spots. */
  state: 'kept' | 'scraped' | 'new' | 'empty' | 'closed';
  name: string;
  artKey: string;
  /** A new sticker that is bought when the craft is made. */
  price?: string;
  /** It sits on the side of the gun the first view does not show. */
  back: boolean;
  /** How many stickers lie on this same spot, this one included. */
  pile: number;
  /** The game would not show it: no gun under it. */
  offGun: boolean;
}

interface StudioStripProps {
  places: readonly StudioPlace[];
  selected: number | null;
  images: Map<string, string>;
  onPick: (slot: number) => void;
}

/** The sticker's name without the word every one of them starts with. */
export const shortName = (name: string): string => name.replace(/^Sticker \| /, '');

// The row with the places on the gun.
export function StudioStrip({ places, selected, images, onPick }: StudioStripProps) {
  const { t } = useI18n();
  const says = (place: StudioPlace): string => {
    if (place.offGun) return t('studio.notShown');
    if (place.state === 'new') return place.price ?? t('studio.tagNew');
    if (place.state === 'scraped') return t('studio.tagOff');
    if (place.pile > 1) return t('studio.tagPile').replace('{n}', String(place.pile));
    if (place.back) return t('studio.tagBack');
    return '';
  };
  return (
    <ul className="studio__places">
      {places.map((place) => {
        const art = place.artKey ? images.get(place.artKey) : undefined;
        const number = String(place.slot + 1);
        if (place.state === 'empty' || place.state === 'closed') {
          return (
            <li key={place.slot}>
              <span
                className={`studio__place studio__place--${place.state}`}
                title={place.state === 'closed' ? t('studio.onlyFree') : t('studio.spotN').replace('{n}', number)}
              >
                <span className="studio__place-number">{number}</span>
                <span className="studio__place-tag">{t('studio.tagEmpty')}</span>
              </span>
            </li>
          );
        }
        const on = selected === place.slot;
        return (
          <li key={place.slot}>
            <button
              type="button"
              className={`studio__place studio__place--${place.state}${on ? ' studio__place--on' : ''}${place.offGun ? ' studio__place--offgun' : ''}`}
              aria-pressed={on}
              title={shortName(place.name)}
              onClick={() => onPick(place.slot)}
            >
              <span className="studio__place-number">{number}</span>
              {art ? <img src={art} alt={shortName(place.name)} /> : <span className="studio__place-blank">{shortName(place.name)}</span>}
              <span className="studio__place-tag">{says(place)}</span>
            </button>
          </li>
        );
      })}
    </ul>
  );
}
