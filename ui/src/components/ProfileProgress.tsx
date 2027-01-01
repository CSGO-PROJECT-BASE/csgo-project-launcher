// Level, XP, prestige and Case Watch.

import { useEffect, useState } from 'react';

import { Panel } from './Panel';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus, ProgressView, WatchHistoryView, WatchCaseRow } from '../bridge/types';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import './ProfileProgress.css';

interface ProfileProgressProps {
  status: BridgeStatus;
  steamId: string;
  isOwn: boolean;
}

/** "de_mirage" -> "Mirage". */
function mapName(raw: string): string {
  const bare = raw.replace(/^[a-z]{2}_/, '').replace(/_/g, ' ');
  return bare ? bare.charAt(0).toUpperCase() + bare.slice(1) : '';
}

function day(seconds: number): string {
  if (!seconds) return '';
  return new Date(seconds * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'short' });
}

const VERDICT_KEYS: Record<string, MessageKey> = {
  cheating: 'prg.watch.v.cheating',
  griefing: 'prg.watch.v.griefing',
  clear: 'prg.watch.v.clear',
  waiting: 'prg.watch.v.waiting',
  postponed: 'prg.watch.v.postponed',
};

const OUTCOME_KEYS: Record<string, MessageKey> = {
  open: 'prg.watch.o.open',
  cheating: 'prg.watch.o.cheating',
  griefing: 'prg.watch.o.griefing',
  clear: 'prg.watch.o.clear',
  split: 'prg.watch.o.split',
  expired: 'prg.watch.o.expired',
};

/**
 * Level, XP and Prestige on every profile (2 Nov 2026), and on your own one
 * this week's XP, XP Overload and your Case Watch history. The numbers
 * are the host's (profile/progress, profile/watch); the rules are in
 * include/csgo_project/progression.hpp and case_watch.hpp.
 */
export function ProfileProgress({ status, steamId, isOwn }: ProfileProgressProps) {
  const t = useT();
  const [progress, setProgress] = useState<ProgressView | null>(null);
  const [watch, setWatch] = useState<WatchHistoryView | null>(null);

  useEffect(() => {
    if (status !== 'ready') return;
    let cancelled = false;
    bridge
      .invoke('profile/progress', isOwn ? {} : { steamId })
      .then((result) => {
        if (!cancelled) setProgress(result);
      })
      .catch(() => {
        if (!cancelled) setProgress(null);
      });
    if (isOwn) {
      bridge
        .invoke('profile/watch')
        .then((result) => {
          if (!cancelled) setWatch(result);
        })
        .catch(() => {
          if (!cancelled) setWatch(null);
        });
    } else {
      setWatch(null);
    }
    return () => {
      cancelled = true;
    };
  }, [status, steamId, isOwn]);

  if (!progress) return null;

  const perLevel = progress.xpPerLevel || 5000;
  const levelPercent = Math.max(0, Math.min(100, (progress.levelXp / perLevel) * 100));
  const weekCap = progress.weekCap ?? 0;
  const weekXp = progress.weekXp ?? 0;
  const weekPercent = weekCap > 0 ? Math.max(0, Math.min(100, (weekXp / weekCap) * 100)) : 0;

  return (
    <>
      <Panel title={t('prg.title')} subtitle={isOwn ? t('prg.subtitleOwn') : t('prg.subtitleOther')}>
        <div className="progress-card">
          <div className="progress-card__medal" aria-hidden="true">
            {progress.prestige > 0 ? progress.prestige : '–'}
          </div>
          <div className="progress-card__body">
            <p className="progress-card__headline">
              {t('prg.level').replace('{level}', String(progress.level))}
              {progress.prestige > 0 && (
                <span className="progress-card__prestige">
                  {progress.medalName
                    ? progress.medalName
                    : t('prg.prestigeCount').replace('{count}', String(progress.prestige))}
                </span>
              )}
            </p>
            <div className="progress-bar" role="progressbar" aria-valuemin={0} aria-valuemax={perLevel} aria-valuenow={progress.levelXp}>
              <div className="progress-bar__fill" style={{ width: `${levelPercent}%` }} />
            </div>
            <p className="progress-card__note">
              {progress.level >= 40
                ? t('prg.toPrestige').replace('{xp}', String(perLevel - progress.levelXp))
                : t('prg.toNext')
                    .replace('{xp}', String(perLevel - progress.levelXp))
                    .replace('{level}', String(progress.level + 1))}
            </p>
            {progress.prestige === 0 && <p className="progress-card__note">{t('prg.prestigeHint')}</p>}
          </div>
        </div>

        {isOwn && (
          <div className="metrics">
            <div className="metric">
              <p className="metric__label overline">{t('prg.week')}</p>
              <p className="metric__value">
                {weekXp.toLocaleString()} / {weekCap.toLocaleString()}
              </p>
              <div className="progress-bar progress-bar--thin">
                <div
                  className={progress.overload ? 'progress-bar__fill progress-bar__fill--overload' : 'progress-bar__fill'}
                  style={{ width: `${weekPercent}%` }}
                />
              </div>
            </div>
            <div className="metric">
              <p className="metric__label overline">{t('prg.bonus')}</p>
              <p className="metric__value">{(progress.bonusLeft ?? 0).toLocaleString()}</p>
            </div>
            <div className="metric">
              <p className="metric__label overline">{t('prg.overload')}</p>
              <p className={progress.overload ? 'metric__value progress-overload' : 'metric__value'}>
                {progress.overload
                  ? t('prg.overloadOn').replace('{weeks}', String(progress.streak || 1))
                  : progress.streak > 0
                    ? t('prg.streak').replace('{weeks}', String(progress.streak))
                    : t('prg.overloadOff')}
              </p>
            </div>
          </div>
        )}
        {isOwn && <p className="progress-card__note progress-card__rules">{t('prg.rules')}</p>}
        {isOwn && progress.catchUp && <p className="notice">{t('prg.catchUp')}</p>}
      </Panel>

      {isOwn && watch && <WatchHistory watch={watch} />}
    </>
  );
}

function WatchHistory({ watch }: { watch: WatchHistoryView }) {
  const t = useT();
  const accuracy = watch.decided > 0 ? Math.round((watch.agreed / watch.decided) * 100) : null;
  // Good in green, alright in blue, bad in red, like the rest of the stats.
  const accuracyClass =
    accuracy === null ? '' : accuracy >= 80 ? 'stat--good' : accuracy >= 60 ? 'stat--ok' : 'stat--bad';

  return (
    <Panel title={t('prg.watch.title')} subtitle={t('prg.watch.subtitle')}>
      <p className={watch.eligible ? 'notice' : 'notice notice--warning'}>
        {watch.eligible
          ? t('prg.watch.eligible')
              .replace('{today}', String(watch.today))
              .replace('{perDay}', String(watch.perDay))
          : watch.why || t('prg.watch.notEligible')}
      </p>
      <div className="metrics">
        <div className="metric">
          <p className="metric__label overline">{t('prg.watch.answered')}</p>
          <p className="metric__value">{watch.answered}</p>
        </div>
        <div className="metric">
          <p className="metric__label overline">{t('prg.watch.right')}</p>
          <p className={`metric__value ${accuracyClass}`}>{accuracy === null ? '–' : `${accuracy}%`}</p>
        </div>
        <div className="metric">
          <p className="metric__label overline">{t('prg.watch.decided')}</p>
          <p className="metric__value">{watch.decided}</p>
        </div>
      </div>
      {watch.cases.length === 0 ? (
        <p className="progress-card__note">{t('prg.watch.none')}</p>
      ) : (
        <table className="watch-table">
          <thead>
            <tr>
              <th>{t('prg.watch.col.case')}</th>
              <th>{t('prg.watch.col.map')}</th>
              <th>{t('prg.watch.col.yours')}</th>
              <th>{t('prg.watch.col.decided')}</th>
              <th>{t('prg.watch.col.reward')}</th>
            </tr>
          </thead>
          <tbody>
            {watch.cases.map((row) => (
              <WatchRow key={row.caseId} row={row} />
            ))}
          </tbody>
        </table>
      )}
    </Panel>
  );
}

// One Case Watch case.
function WatchRow({ row }: { row: WatchCaseRow }) {
  const t = useT();
  const verdictKey = VERDICT_KEYS[row.verdict];
  const outcomeKey = OUTCOME_KEYS[row.outcome];
  const agreedClass = row.agreed === 1 ? 'stat--good' : row.agreed === 0 ? 'stat--bad' : '';
  let reward = '';
  if (row.agreed === 1) {
    reward = row.reward ? t('prg.watch.rewardCase').replace('{case}', row.reward) : t('prg.watch.rewardXp');
  } else if (row.agreed === 0) {
    reward = t('prg.watch.rewardNone');
  }
  return (
    <tr>
      <td>
        #{row.caseId}
        <span className="watch-table__date">{day(row.answeredAt || row.assignedAt)}</span>
      </td>
      <td>{mapName(row.map)}</td>
      <td>{verdictKey ? t(verdictKey) : row.verdict}</td>
      <td className={agreedClass}>{outcomeKey ? t(outcomeKey) : row.outcome}</td>
      <td>{reward}</td>
    </tr>
  );
}
