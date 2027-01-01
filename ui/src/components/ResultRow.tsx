import { rarityClass, splitItemName } from './ItemCard';
import { floatPatternText } from './QuickOpenLive';
import type { QuickOpenItem } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { rarityLabelKey } from '../pages/itemFilters';
import './ResultRow.css';

/**
 * One item that something GAVE the player (R2, 20 Oct 2026): a quick open's
 * pull, a match drop, a trade-up's haul. These were three different lines on
 * three screens -- a ranked board with art, a text-only grid, another
 * text-only grid -- and are one now: the artwork in the game's item well with
 * its grade underneath, the name split the way the game splits it (weapon,
 * then the finish in its grade's colour), what it is, and what it is worth.
 *
 * `board` is the ranked list (best first, price at the end); `cell` is the
 * grid of everything, where the price joins the details to fit the column.
 */
export type ResultItem = Pick<
  QuickOpenItem,
  'id' | 'artKey' | 'name' | 'rarity' | 'statTrak' | 'souvenir' | 'wear' | 'floatValue' | 'pattern' | 'price'
> & { from?: string; instaSold?: boolean };

export function ResultRow({
  item,
  art,
  layout = 'cell',
  rank,
  fresh = false,
  showFrom = false,
}: {
  item: ResultItem;
  art?: string;
  layout?: 'board' | 'cell';
  rank?: number;
  fresh?: boolean;
  showFrom?: boolean;
}) {
  const t = useT();
  const grade = rarityClass(item.rarity);
  const gradeKey = rarityLabelKey(item.rarity);
  const { weapon, finish } = splitItemName(item.name, item.statTrak, item.souvenir);
  const quality = [item.statTrak ? 'StatTrak™' : '', item.souvenir ? t('am.souvenir') : ''].filter(Boolean).join(' ');
  const floatLine = floatPatternText(item as QuickOpenItem, t('itm.card.pattern'));
  const details = [gradeKey ? t(gradeKey) : item.rarity, item.wear, floatLine, layout === 'cell' ? item.price : null]
    .filter(Boolean)
    .join(' · ');

  const classes = ['result-row', `result-row--${layout}`, `result-row--${grade}`];
  if (fresh) classes.push('result-row--fresh');
  if (item.instaSold) classes.push('result-row--sold');

  return (
    <li className={classes.join(' ')}>
      {rank !== undefined && <span className="result-row__rank">{rank}</span>}
      <span className="result-row__well" aria-hidden="true">
        {art ? <img src={art} alt="" draggable={false} loading="lazy" /> : null}
        <span className="result-row__bar" />
      </span>
      <span className="result-row__words">
        <span className="result-row__name" title={item.name}>
          {quality && <span className="result-row__quality">{quality} </span>}
          <span className="result-row__weapon">{weapon}</span>
          {finish && <span className={`result-row__finish rarity-text--${grade}`}>{finish}</span>}
        </span>
        <span className="result-row__meta">{details}</span>
        {showFrom && item.from && (
          <span className="result-row__meta result-row__from">{t('itm.qo.from').replace('{name}', item.from)}</span>
        )}
      </span>
      {(layout === 'board' || item.instaSold) && (
        <span className="result-row__end">
          {layout === 'board' && <span className="result-row__price">{item.price ?? '–'}</span>}
          {item.instaSold && <span className="qo-sold-tag">{t('itm.qo.insta.soldTag')}</span>}
        </span>
      )}
    </li>
  );
}
