import { clock } from '../analysis';
import type { AnalysisPlayer, AnalysisReview, Perks } from '../analysis';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';

/**
 * The moments of the map worth another look, for one player: mistakes to
 * learn from and highlights to enjoy, each with a Watch button that opens
 * the 2D replay at that moment.
 *
 * At the top, the player's best highlight of the map: what it was and when.
 * Who sees it follows the owners' switch for clips (Admin, Donator perks).
 * The button that makes a video of it moved to the top of the match's page,
 * above the scoreboard, on 7 Oct 2026 (MatchClipBar.tsx); for the viewer's
 * own highlight this card says so.
 */

const KIND: Record<AnalysisReview['kind'], MessageKey> = {
  teamFlash: 'an.rev.teamFlash',
  teamKill: 'an.rev.teamKill',
  teamDamage: 'an.rev.teamDamage',
  unusedUtility: 'an.rev.unusedUtility',
  isolatedDeath: 'an.rev.isolatedDeath',
  multiKill: 'an.rev.multiKill',
  clutchWon: 'an.rev.clutchWon',
  wallbang: 'an.rev.wallbang',
  smokeKill: 'an.rev.smokeKill',
  noScope: 'an.rev.noScope',
};

export function ReviewView({
  player,
  perks,
  hasReplay,
  nameOf,
  onWatch,
  yours,
}: {
  player: AnalysisPlayer;
  perks: Perks | null;
  hasReplay: boolean;
  /** True when the picked player is the viewer. */
  yours: boolean;
  nameOf: (steamId: string | undefined) => string;
  onWatch: (round: number, seconds: number, to?: number) => void;
}) {
  const t = useT();
  const items = player.review ?? [];
  const mistakes = items.filter((item) => !item.good);
  const highlights = items.filter((item) => item.good);
  const best = player.highlight;
  // A launcher from before the switch does not say: then it is staff and members.
  const unlocked = perks !== null && (perks.mayClip ?? (perks.staff || perks.supporter));
  const off = perks?.clips === 'off';

  const line = (item: AnalysisReview) =>
    t(KIND[item.kind] ?? 'an.rev.multiKill')
      .replace('{n}', String(item.n ?? 0))
      .replace('{name}', nameOf(item.other));
  const bestTitle = best?.title
    ? best.title
    : best
    ? t(best.kind === 'ace' ? 'an.best.ace' : best.kind === 'clutch' ? 'an.best.clutch' : 'an.best.multi')
        .replace('{n}', String(best.kills))
        .replace('{x}', String(best.versus ?? 0))
    : '';

  const list = (title: string, rows: AnalysisReview[], empty: string, good: boolean) => (
    <div className="areview__column">
      <p className="overline">
        {title} <span className="row__meta">{rows.length}</span>
      </p>
      {rows.length === 0 && <p className="row__meta">{empty}</p>}
      {rows.map((item, index) => (
        <div key={index} className={`areview__item${good ? ' areview__item--good' : ' areview__item--bad'}`}>
          <span className="areview__when">
            {t('an.rounds.round').replace('{n}', String(item.round))} · {clock(item.t)}
          </span>
          <span className="areview__text">{line(item)}</span>
          {hasReplay && (
            <button type="button" className="awatch" onClick={() => onWatch(item.round, Math.max(0, item.t - (good ? 12 : 6)))}>
              {t('an.watch')}
            </button>
          )}
        </div>
      ))}
    </div>
  );

  return (
    <div className="areview">
      {best && !off && (
        <div className={`abest${unlocked ? '' : ' abest--locked'}`}>
          <div className="abest__text">
            <p className="overline abest__label">{t('an.best.title')}</p>
            {unlocked ? (
              <>
                <p className="abest__title">{bestTitle}</p>
                <p className="row__meta">
                  {t('an.rounds.round').replace('{n}', String(best.round))} · {clock(best.from)} – {clock(best.to)}
                </p>
              </>
            ) : (
              <p className="row__meta row__meta--wrap abest__lock">{t('an.best.locked')}</p>
            )}
          </div>
        </div>
      )}
      {best && !off && unlocked && yours && <p className="row__meta row__meta--wrap abest__clip">{t('cb.moved')}</p>}
      <div className="areview__columns">
        {list(t('an.rev.mistakes'), mistakes, t('an.rev.noMistakes'), false)}
        {list(t('an.rev.highlights'), highlights, t('an.rev.noHighlights'), true)}
      </div>
    </div>
  );
}
