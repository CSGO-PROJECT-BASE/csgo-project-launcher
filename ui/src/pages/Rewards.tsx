// What each rank is paid at a season's end.

import { useEffect, useMemo, useState } from 'react';

import { Panel } from '../components/Panel';
import { tierClass } from '../rankTier';
import { useEloProfile, useSeasonRewards } from '../bridge/useBridge';
import type { BridgeStatus, SeasonRewardBand } from '../bridge/types';
import { useI18n, useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './Rewards.css';

interface RewardsProps {
  status: BridgeStatus;
}

/**
 * What every rank is paid when the season ends.
 *
 * READ-ONLY, AND NOT A SECOND COPY OF THE NUMBERS. Every figure on this page
 * comes from `season-rewards/table`, which reads the same rows the admin card
 * edits -- so the page a player is looking at cannot disagree with what they
 * are actually paid. A table typed into TypeScript would have been half the
 * code and would have been wrong the first time somebody edited C1.
 *
 * THE LADDER IS NOT REINVENTED HERE EITHER. The tier names arrive as the
 * strings cs::rank_tier_for_rating produces, and `tierClass` only picks a
 * colour for a label the launcher already chose (see rankTier.ts, which
 * explains why at some length).
 *
 * MONEY IS NEVER FORMATTED HERE. Each row carries a finished string alongside
 * its canonical cents; this page draws the string. The band headers are the
 * same -- "up to <price>" is a range the launcher formatted, in the player's
 * display currency, by the same function that prices the shop.
 */

/**
 * Band key -> its column heading.
 *
 * The three seeded bands are translated; anything else an admin invents falls
 * back to its own name. That fallback is the point of the lookup being partial
 * rather than exhaustive -- the band set is data an operator edits, so this
 * page cannot be written as though it knows every band that will ever exist.
 */
const BAND_LABEL: Partial<Record<string, MessageKey>> = {
  cheap: 'rewards.band.cheapCases',
  medium: 'rewards.band.mediumCases',
  expensive: 'rewards.band.expensiveCases',
};

/** "Cheap cases", not "Cheap" (8 Oct 2026): the cells under it are bare
 *  counts, and the heading is what says they are counts of cases. */
function bandLabel(band: string, t: (key: MessageKey) => string): string {
  const key = BAND_LABEL[band];
  return key === undefined ? t('rewards.band.otherCases').replace('{name}', band) : t(key);
}

/**
 * The countdown, in the shop's own shape.
 *
 * Against the LAUNCHER's clock, not the browser's: `season.now` travels with
 * the window for exactly this reason, and the offset between the two is held
 * constant so a machine whose clock is adrift counts down to the same instant
 * the backend does.
 */
function useCountdown(endsAt: number, launcherNow: number): string {
  const t = useT();
  /*
   * The skew between the launcher's clock and this machine's.
   *
   * MEASURED WHEN THE ANSWER ARRIVES, not when the component mounts. This was
   * a `useState` lazy initialiser, which runs exactly once on the FIRST
   * render -- and on the first render `season` is still null, so `launcherNow`
   * is the 0 the caller substitutes while the read is in flight. The skew was
   * therefore fixed at -(the current epoch), the clock read as 1 January 1970,
   * and the countdown showed the twenty thousand days between then and the end
   * of the season. It never recovered, because the initialiser never ran
   * again.
   *
   * Keyed on `launcherNow` so it is re-measured once per answer, and zero
   * until there IS an answer -- an unmeasured skew is the local clock, which
   * is off by seconds at worst, rather than by fifty-six years.
   *
   * This is the same shape Shop.tsx's countdown uses, and for the same reason;
   * the two are meant to agree about what time it is.
   */
  const offset = useMemo(
    () => (launcherNow > 0 ? launcherNow - Math.floor(Date.now() / 1000) : 0),
    [launcherNow],
  );
  const [now, setNow] = useState(() => Math.floor(Date.now() / 1000) + offset);
  useEffect(() => {
    // Re-seed immediately as well as on the interval: waiting a whole second
    // to correct a skew that has just been measured is a visible jump.
    setNow(Math.floor(Date.now() / 1000) + offset);
    const timer = window.setInterval(
      () => setNow(Math.floor(Date.now() / 1000) + offset),
      1000,
    );
    return () => window.clearInterval(timer);
  }, [offset]);

  const remaining = Math.max(0, endsAt - now);
  const days = Math.floor(remaining / 86400);
  const hours = Math.floor((remaining % 86400) / 3600);
  const minutes = Math.floor((remaining % 3600) / 60);
  const seconds = remaining % 60;
  const pad = (value: number) => (value < 10 ? `0${value}` : String(value));
  return days > 0
    ? `${days}${t('time.daysShort')} ${pad(hours)}:${pad(minutes)}:${pad(seconds)}`
    : `${pad(hours)}:${pad(minutes)}:${pad(seconds)}`;
}

/** How many cases a row pays out of one band. Unknown band -> nothing. */
function countForBand(
  row: { expensive: number; medium: number; cheap: number },
  band: string,
): number {
  if (band === 'expensive') return row.expensive;
  if (band === 'medium') return row.medium;
  if (band === 'cheap') return row.cheap;
  return 0;
}

export function Rewards({ status }: RewardsProps) {
  const { t } = useI18n();
  const { rewards, error } = useSeasonRewards(status);
  // The player's CURRENT tier, for the highlighted row. It comes from the Elo
  // service rather than from the reward table, because it is a fact about the
  // player and not about the policy -- and the service already withholds it
  // while they are in placements, which is exactly the case where highlighting
  // a row would be a promise nobody has made.
  const { elo } = useEloProfile(status);
  const yourTier = elo?.ratingVisible ? (elo.rankTier ?? null) : null;

  const season = rewards?.season;
  const countdown = useCountdown(season?.endsAt ?? 0, season?.now ?? 0);

  if (rewards === null) {
    return (
      <Panel title={t('rewards.title')}>
        <div className="empty-state">
          <p className="overline empty-state__title">
            {error ? t('rewards.unavailable') : t('rewards.loading')}
          </p>
          {error && <p className="empty-state__detail">{error}</p>}
        </div>
      </Panel>
    );
  }

  // Cheapest column first, which is how the bands are ordered and how the
  // table below reads: the widest, commonest column on the left.
  const bands: SeasonRewardBand[] = [...rewards.bands].sort(
    (left, right) => left.sortOrder - right.sortOrder,
  );

  // The 25-game rule. A season only pays players who played at least
  // `gamesNeeded` matches in it; the host counts them the same way the payout
  // will. `seasonGames` is -1 (or missing on an older host) when it could not
  // say, and then only the rule itself is shown, not a progress bar.
  const gamesNeeded = rewards.seasonGamesNeeded ?? 25;
  const gamesPlayed =
    typeof rewards.seasonGames === 'number' && rewards.seasonGames >= 0 ? rewards.seasonGames : null;
  const gamesLeft = gamesPlayed === null ? 0 : Math.max(0, gamesNeeded - gamesPlayed);
  const gamesPercent =
    gamesPlayed === null ? 0 : Math.min(100, Math.round((gamesPlayed / Math.max(1, gamesNeeded)) * 100));

  return (
    <Panel
      title={t('rewards.title')}
      subtitle={t('rewards.subtitle')}
      actions={
        season ? (
          <span className="rewards__countdown">
            <span className="overline">{t('rewards.endsIn')}</span>
            <span className="rewards__clock">{countdown}</span>
          </span>
        ) : undefined
      }
    >
      {gamesPlayed !== null && (
        <div className={`rewards__games${gamesLeft === 0 ? ' rewards__games--done' : ''}`}>
          <div className="rewards__games-head">
            <span className="overline">{t('rewards.games.label')}</span>
            <span className="rewards__games-count">
              {gamesPlayed} / {gamesNeeded}
            </span>
          </div>
          <div
            className="rewards__games-bar"
            role="progressbar"
            aria-label={t('rewards.games.label')}
            aria-valuemin={0}
            aria-valuemax={gamesNeeded}
            aria-valuenow={Math.min(gamesPlayed, gamesNeeded)}
          >
            <span style={{ width: `${gamesPercent}%` }} />
          </div>
          <p className="rewards__games-text">
            {gamesLeft === 0
              ? t('rewards.games.done')
              : t('rewards.games.left').replace('{left}', String(gamesLeft))}
          </p>
        </div>
      )}

      <div className="rewards__scroll">
        <table className="rewards">
          <thead>
            <tr>
              <th scope="col">{t('rewards.rank')}</th>
              {bands.map((band) => (
                <th scope="col" key={band.band}>
                  <span className="rewards__band">{bandLabel(band.band, t)}</span>
                  {/* The range, formatted by the launcher in the player's own
                      currency. Drawn once here rather than per row, because it
                      is a property of the column. */}
                  <span className="rewards__range">
                    {band.min} – {band.max}
                  </span>
                </th>
              ))}
              <th scope="col">{t('rewards.money')}</th>
            </tr>
          </thead>
          <tbody>
            {rewards.tiers.map((row) => {
              const yours = yourTier !== null && yourTier === row.tier;
              return (
                <tr key={row.tier} className={yours ? 'rewards__row--yours' : undefined}>
                  <th scope="row">
                    <span className={`rewards__tier rank-tier--${tierClass(row.tier)}`}>{row.tier}</span>
                    {yours && <span className="rewards__you">{t('rewards.yourRank')}</span>}
                  </th>
                  {bands.map((band) => {
                    const count = countForBand(row, band.band);
                    return (
                      <td key={band.band} className={count === 0 ? 'rewards__zero' : undefined}>
                        {count}
                      </td>
                    );
                  })}
                  {/* The finished string, never a number this page formatted. */}
                  <td className={row.moneyCents === 0 ? 'rewards__zero' : 'rewards__money'}>
                    {row.money}
                  </td>
                </tr>
              );
            })}
          </tbody>
        </table>
      </div>

      <p className="rewards__note">{t('rewards.note')}</p>
      <p className="rewards__note">
        {t('rewards.games.rule').replace('{needed}', String(gamesNeeded))}
      </p>
    </Panel>
  );
}
