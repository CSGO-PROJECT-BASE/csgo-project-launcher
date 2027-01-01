import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import type { ReactNode } from 'react';
import { createPortal } from 'react-dom';

import { Button } from './Button';
import type { MessageKey } from '../i18n/catalog';
import { useI18n } from '../i18n/i18n';
import { mapTitle } from '../radar';
import type { YearCard, YearFact, YearOurs } from '../yearCard';
import { countWords, yearDate } from '../yearCard';
import { OOPSIES_YEAR, withYear } from '../yearSeason';
import { YearTrialNote } from './YearTrialNote';
import './YearRecap.css';

/**
 * Year recap (24 Dec 2026, game-designer "Year recap for 31 December", the
 * look the owner approved on the example cards). A short run of screens before
 * the picture: your matches, your map, your best moment, a few facts, what we
 * did with the year.
 *
 * - Nothing moves on by itself and there is no sound. Click, the arrow keys or
 *   space go forward; Back, Skip to my picture and Esc always work.
 * - A screen with nothing to show is left out, never shown empty or with a 0.
 * - Everything shown comes from the host (YearCardService); nothing is worked
 *   out here but the words around it. Nothing that shames: no losses, deaths,
 *   rates or ranks.
 * - With Windows animations off (prefers-reduced-motion) it stays still.
 */


interface Screen {
  id: string;
  /** The bright blue card (best clutch). */
  blue?: boolean;
  body: ReactNode;
}

type T = (key: MessageKey) => string;

function number(n: number, locale: string): string {
  try {
    return n.toLocaleString(locale);
  } catch {
    return String(n);
  }
}

function factLine(fact: YearFact, t: T, locale: string): string {
  const n = number(fact.n, locale);
  switch (fact.fact) {
    case 'busiestDay':
      return t('yr.rc.fact.busiestDay')
        .replace('{date}', fact.date ? yearDate(fact.date, locale) : '')
        .replace('{n}', n);
    case 'winsInRow':
      return t('yr.rc.fact.winsInRow').replace('{n}', n);
    case 'mvps':
      return t('yr.rc.fact.mvps').replace('{n}', n);
    case 'rounds':
      return t('yr.rc.fact.rounds').replace('{n}', n);
    case 'headshots':
      return t('yr.rc.fact.headshots').replace('{n}', n);
    default:
      return '';
  }
}

/** The card's year and the days it counts from and to, all from the host (29 Dec 2026). */
export interface RecapYear {
  year: number;
  from?: string;
  to?: string;
}

/** The screens this player gets, in order (design parts 1 and 6). `t` has the year filled in. */
export function recapScreens(
  card: YearCard,
  ours: YearOurs | undefined,
  t: T,
  locale: string,
  { year, from, to }: RecapYear,
): Screen[] {
  // 2026's lines name its dates in words; any other year uses the host's.
  const dated = year !== OOPSIES_YEAR && from && to;
  const screens: Screen[] = [];
  const played = card.card === 'full' || card.card === 'small';

  if (played && card.matches) {
    screens.push({
      id: 'matches',
      body: (
        <>
          <p className="year-recap__kicker">{t('yr.rc.played')}</p>
          <p className="year-recap__big">
            {countWords(t, 'yr.rc.matches', card.matches).replace(String(card.matches), number(card.matches, locale))}
          </p>
          {card.won ? <p className="year-recap__line year-recap__line--blue">{t('yr.rc.won').replace('{n}', number(card.won, locale))}</p> : null}
          {card.daysPlayed ? (
            <p className="year-recap__line">{t('yr.rc.days').replace('{n}', number(card.daysPlayed, locale))}</p>
          ) : null}
          <p className="year-recap__small">
            {dated
              ? t('yr.rc.fromTo').replace('{first}', yearDate(from, locale)).replace('{last}', yearDate(to, locale))
              : t('yr.rc.from')}
          </p>
        </>
      ),
    });
  }

  if (played && card.map) {
    screens.push({
      id: 'map',
      body: (
        <>
          <p className="year-recap__kicker">{t('yr.rc.keptGoing')}</p>
          <p className="year-recap__big year-recap__big--blue">{mapTitle(card.map[0])}</p>
          <p className="year-recap__line">{countWords(t, 'yr.rc.there', card.map[1]).replace('{n}', number(card.map[1], locale))}</p>
          {card.gun ? (
            <p className="year-recap__line">
              {t('yr.rc.gun').replace('{gun}', card.gun[0]).replace('{n}', number(card.gun[1], locale))}
            </p>
          ) : null}
        </>
      ),
    });
  }

  if (played && card.clutch) {
    const [against, total] = card.clutch;
    screens.push({
      id: 'clutch',
      blue: true,
      body: (
        <>
          <p className="year-recap__kicker">
            {against === 1 ? t('yr.rc.clutchOne') : t('yr.rc.clutchMany').replace('{n}', number(against, locale))}
          </p>
          <p className="year-recap__huge">1v{against}</p>
          <p className="year-recap__big">{t('yr.rc.wonIt')}</p>
          <p className="year-recap__small">
            {countWords(t, 'yr.rc.clutchSmall', total).replace('{n}', number(total, locale))}
          </p>
        </>
      ),
    });
  } else if (played && card.best) {
    screens.push({
      id: 'best',
      body: (
        <>
          <p className="year-recap__kicker">{t('yr.rc.bestTitle')}</p>
          <p className="year-recap__big">
            {countWords(t, 'yr.rc.kills', card.best.kills).replace(String(card.best.kills), number(card.best.kills, locale))}
          </p>
          <p className="year-recap__line year-recap__line--blue">{t('yr.rc.onMap').replace('{map}', mapTitle(card.best.map))}</p>
        </>
      ),
    });
  }

  if (played && card.facts && card.facts.length > 0) {
    screens.push({
      id: 'facts',
      body: (
        <>
          <p className="year-recap__kicker">{t('yr.rc.factsTitle')}</p>
          <ul className="year-recap__facts">
            {card.facts.map((fact) => (
              <li key={fact.fact}>{factLine(fact, t, locale)}</li>
            ))}
          </ul>
        </>
      ),
    });
  }

  if (card.card === 'here') {
    screens.push({
      id: 'here',
      body: (
        <>
          <p className="year-recap__big">{t('yr.rc.hereTitle')}</p>
          {card.first ? (
            <p className="year-recap__line">
              {t('yr.pic.hereLine')
                .replace('{date}', yearDate(card.first[0], locale))
                .replace('{map}', mapTitle(card.first[1]))}
            </p>
          ) : null}
          {card.best ? (
            <p className="year-recap__line year-recap__line--blue">
              {countWords(t, 'yr.rc.hereBest', card.best.kills)
                .replace('{n}', number(card.best.kills, locale))
                .replace('{map}', mapTitle(card.best.map))}
            </p>
          ) : null}
        </>
      ),
    });
  }

  if (card.card === 'none') {
    screens.push({
      id: 'welcome',
      body: (
        <>
          <p className="year-recap__big">{t('yr.none.title')}</p>
          <p className="year-recap__line">{t('yr.none.text')}</p>
        </>
      ),
    });
  }

  // What we did with 2026: each line only when the host has it.
  const rows: [string, string][] = [];
  if (ours?.matches) rows.push([t('yr.rc.usMatches'), number(ours.matches, locale)]);
  if (ours?.updates) rows.push([t('yr.rc.usUpdates'), t('yr.rc.usUpdatesValue').replace('{n}', number(ours.updates, locale))]);
  if (ours?.playersADay) {
    rows.push([
      t('yr.rc.usPlayers'),
      t('yr.rc.usPlayersValue')
        .replace('{a}', number(ours.playersADay[0], locale))
        .replace('{b}', number(ours.playersADay[1], locale)),
    ]);
  }
  if (ours?.busiestDay) rows.push([t('yr.rc.usBusiest'), yearDate(ours.busiestDay, locale)]);
  if (rows.length > 0) {
    screens.push({
      id: 'ours',
      body: (
        <>
          <p className="year-recap__kicker">{t('yr.rc.usKicker')}</p>
          <p className="year-recap__big">{t('yr.rc.usTitle')}</p>
          <dl className="year-recap__rows">
            {rows.map(([label, value]) => (
              <div key={label} className="year-recap__row">
                <dt>{label}</dt>
                <dd>{value}</dd>
              </div>
            ))}
          </dl>
          <p className="year-recap__small">
            {dated ? t('yr.rc.usSmallTo').replace('{last}', yearDate(to, locale)) : t('yr.rc.usSmall')}
          </p>
        </>
      ),
    });
  }

  if (card.card === 'full' || card.card === 'small' || card.card === 'here') {
    screens.push({
      id: 'share',
      body: <p className="year-recap__big">{t('yr.rc.shareTitle')}</p>,
    });
  }
  return screens;
}

/**
 * The run of screens. `onPicture` opens the picture window (screen 9, built
 * and reviewed for Your 2026); `onFindMatch` is for a player with no matches yet.
 */
export function YearRecap({
  card,
  ours,
  year,
  from,
  to,
  trial,
  onClose,
  onPicture,
  onFindMatch,
}: {
  card: YearCard;
  ours?: YearOurs;
  year: number;
  from?: string;
  to?: string;
  /** The line of a trial card, staff only (yearTrial.ts). */
  trial?: string;
  onClose: () => void;
  onPicture: () => void;
  onFindMatch: () => void;
}) {
  const { t: words, locale, language } = useI18n();
  const t = useMemo(() => withYear(words, year), [words, year]);
  const screens = useMemo(
    () => recapScreens(card, ours, t, locale, { year, from, to }),
    [card, ours, t, locale, year, from, to],
  );
  const [index, setIndex] = useState(0);
  const last = screens.length - 1;
  const hasPicture = card.card === 'full' || card.card === 'small' || card.card === 'here';
  const rtl = language === 'ar';

  const cardRef = useRef<HTMLDivElement>(null);
  // Focus moves into the window when it opens, so the keys work at once.
  useEffect(() => {
    cardRef.current?.focus();
  }, []);

  const next = useCallback(() => setIndex((at) => Math.min(at + 1, last)), [last]);
  const back = useCallback(() => setIndex((at) => Math.max(at - 1, 0)), []);

  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      // Space on a focused button presses that button, not Next (review, 24 Dec 2026).
      const onControl =
        event.target instanceof HTMLElement && event.target.closest('button, a, input, select, textarea') !== null;
      if (event.key === 'Escape') {
        onClose();
      } else if (event.key === ' ' && onControl) {
        return;
      } else if (event.key === (rtl ? 'ArrowLeft' : 'ArrowRight') || event.key === ' ') {
        event.preventDefault();
        next();
      } else if (event.key === (rtl ? 'ArrowRight' : 'ArrowLeft')) {
        event.preventDefault();
        back();
      }
    };
    document.addEventListener('keydown', onKeyDown);
    return () => document.removeEventListener('keydown', onKeyDown);
  }, [onClose, next, back, rtl]);

  const screen = screens[Math.min(index, last)];
  if (!screen) return null;
  const atEnd = index >= last;

  return createPortal(
    <div className="year-recap" role="dialog" aria-modal="true" aria-label={t('yr.pic.title')} dir={rtl ? 'rtl' : 'ltr'}>
      <div ref={cardRef} tabIndex={-1} className={`year-recap__card${screen.blue ? ' year-recap__card--blue' : ''}`}>
        <div className="year-recap__brand" aria-hidden="true">
          CS:GO <span>PROJECT</span>
        </div>
        <YearTrialNote mark={t('yr.trial.mark')} line={trial} />
        <div
          key={screen.id}
          className="year-recap__screen"
          onClick={() => {
            if (!atEnd) next();
          }}
        >
          {screen.body}
        </div>
        <div className="year-recap__marks" aria-label={t('yr.rc.progress').replace('{n}', String(index + 1)).replace('{m}', String(screens.length))}>
          {screens.map((s, i) => (
            <span key={s.id} className={`year-recap__mark${i === index ? ' year-recap__mark--on' : ''}`} />
          ))}
        </div>
        <div className="year-recap__nav">
          <button type="button" className="year-recap__text-button" onClick={onClose}>
            {t('yr.rc.close')}
          </button>
          {hasPicture && !atEnd ? (
            <button type="button" className="year-recap__text-button" onClick={onPicture}>
              {t('yr.rc.skip')}
            </button>
          ) : null}
          <span className="year-recap__spacer" />
          <Button onClick={back} disabled={index === 0}>
            {t('yr.rc.back')}
          </Button>
          {!atEnd ? (
            <Button onClick={next}>{t('yr.rc.next')}</Button>
          ) : hasPicture ? (
            <Button variant="primary" onClick={onPicture}>
              {t('yr.rc.shareButton')}
            </Button>
          ) : card.card === 'none' ? (
            <Button variant="primary" onClick={onFindMatch}>
              {t('yr.none.button')}
            </Button>
          ) : (
            <Button onClick={onClose}>{t('yr.rc.close')}</Button>
          )}
        </div>
      </div>
    </div>,
    document.body,
  );
}
