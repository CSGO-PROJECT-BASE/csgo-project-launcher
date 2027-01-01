// League and Major prizes.

import { formatMoney } from '../money';
import type { MoneyFormat } from '../money';
import type { TeamRewardTier } from '../bridge/types';
import { useT } from '../i18n/i18n';
import './TeamRewardsTable.css';

interface TeamRewardsTableProps {
  /** 'league' = the season leaderboard's table, 'major' = the bracket's. */
  kind: 'league' | 'major';
  tiers: TeamRewardTier[] | null;
  money: MoneyFormat;
  /** Season matches a team needs before a leaderboard placement is paid. */
  minMatches?: number;
  /** The Major prize pool today, US cents; -1 or absent when unknown (10 Oct 2026). */
  poolCents?: number;
  error?: string | null;
}

/**
 * One prize table as the players read it (8 Oct 2026): what each placement
 * pays every rostered member of the team. The Leaderboard's Rewards tab
 * shows the league table, the Major's its own. The admin editor is
 * TeamRewardsAdminPanel; this draws only.
 */
export function TeamRewardsTable({ kind, tiers, money, minMatches, poolCents, error }: TeamRewardsTableProps) {
  const t = useT();
  if (tiers === null) {
    return <p className="row__meta">{error ?? t('tm.rw.loading')}</p>;
  }
  if (tiers.length === 0) {
    return (
      <div className="empty-state">
        <p className="overline empty-state__title">{t('tm.rw.emptyTitle')}</p>
        <p className="empty-state__detail">{t('tm.rw.emptyDetail')}</p>
      </div>
    );
  }
  const medalClass = (placement: number) =>
    placement === 1 ? 'ladder__pos--gold' : placement === 2 ? 'ladder__pos--silver' : placement === 3 ? 'ladder__pos--bronze' : 'ladder__pos--field';
  const caseLine = (tier: TeamRewardTier) => {
    const parts: string[] = [];
    if (tier.expensive > 0) parts.push(t('tm.rw.expensive').replace('{n}', String(tier.expensive)));
    if (tier.medium > 0) parts.push(t('tm.rw.medium').replace('{n}', String(tier.medium)));
    if (tier.cheap > 0) parts.push(t('tm.rw.cheap').replace('{n}', String(tier.cheap)));
    return parts;
  };
  return (
    <>
      <p className="row__meta row__meta--wrap trw__note">
        {kind === 'league'
          ? t('tm.rw.leagueNote').replace('{min}', String(minMatches ?? 0))
          : t('tm.rw.majorNote')}
      </p>
      <table className="ladder trw">
        <thead>
          <tr>
            <th className="overline ladder__pos">#</th>
            <th className="overline">{t('tm.rw.col.cases')}</th>
            <th className="overline ladder__num trw__money">{t(kind === 'major' ? 'tm.rw.col.pool' : 'tm.rw.col.money')}</th>
            {kind === 'major' && <th className="overline">{t('tm.rw.col.items')}</th>}
          </tr>
        </thead>
        <tbody>
          {tiers.map((tier) => {
            const cases = caseLine(tier);
            return (
              <tr key={tier.placement}>
                <td className="ladder__pos">
                  <span className={`ladder__badge ${medalClass(tier.placement)}`}>{tier.placement}</span>
                </td>
                <td>
                  {cases.length === 0 ? (
                    <span className="trw__none">—</span>
                  ) : (
                    <div className="trw__cases">
                      {cases.map((part) => (
                        <span key={part} className="trw__case">{part}</span>
                      ))}
                    </div>
                  )}
                </td>
                <td className="ladder__num trw__money">
                  {kind === 'major' ? (
                    tier.poolPercent > 0 ? (
                      poolCents !== undefined && poolCents >= 0
                        ? t('tm.rw.poolShare')
                            .replace('{pct}', String(tier.poolPercent))
                            .replace('{amount}', formatMoney(Math.floor((poolCents * tier.poolPercent) / 100), money))
                        : t('tm.rw.poolShareOnly').replace('{pct}', String(tier.poolPercent))
                    ) : (
                      <span className="trw__none">—</span>
                    )
                  ) : tier.moneyCents > 0 ? (
                    formatMoney(tier.moneyCents, money)
                  ) : (
                    <span className="trw__none">—</span>
                  )}
                </td>
                {kind === 'major' && (
                  <td className="trw__items">
                    {tier.items.length === 0 ? (
                      <span className="trw__none">—</span>
                    ) : (
                      <ul className="trw__item-list">
                        {tier.items.map((item, index) => (
                          <li key={`${item.name}-${index}`} className="trw__item">
                            {item.quantity > 1 && <span className="trw__qty">{item.quantity}×</span>}
                            {item.statTrak && <span className="trw__st">{t('tm.rw.stattrak')}</span>}
                            <span className="trw__item-name">{item.name}</span>
                          </li>
                        ))}
                      </ul>
                    )}
                  </td>
                )}
              </tr>
            );
          })}
        </tbody>
      </table>
      <p className="row__meta row__meta--wrap trw__note">{t('tm.rw.perMember')}</p>
    </>
  );
}
