/**
 * The cup's extras, shown before sign-up (25 Dec 2026, rules part 7).
 *
 * Each player's prize in two columns, "Everyone" and "Supporter and
 * Supporter+", written out in full (never "times two"), with the line on who
 * counts, and the memberships won per place. Shown only when the host sends
 * `extras`, which it does only with the extras switched on.
 */
import type { CupState } from '../bridge/types';
import { formatMoney } from '../money';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './CupSupporterPrizes.css';

type T = ReturnType<typeof useT>;

function cellText(cup: CupState, place: number, money: number, cases: number, stars: number, t: T): string {
  const size = Math.max(1, cup.extras?.teamSize ?? 1);
  const each = Math.floor(Math.floor((cup.prizeCents * (cup.split[place - 1] ?? 0)) / 100) / size);
  const parts: string[] = [];
  if (each > 0) parts.push(formatMoney(each * money, cup.money));
  const expensive = (cup.casesExpensive?.[place - 1] ?? 0) * cases;
  const medium = (cup.casesMedium?.[place - 1] ?? 0) * cases;
  if (expensive > 0) parts.push(t('cup.casesExpensive').replace('{n}', String(expensive)));
  if (medium > 0) parts.push(t('cup.casesMedium').replace('{n}', String(medium)));
  const starCount = (cup.stars?.[place - 1] ?? 0) * stars;
  if (starCount > 0) parts.push(t('cup.extras.stars').replace('{n}', starCount.toLocaleString()));
  return parts.join(' · ');
}

// The extra prizes of a cup for members.
export function CupSupporterPrizes({ cup }: { cup: CupState }) {
  const t = useT();
  const extras = cup.extras;
  if (!extras) return null;
  const times = extras.times;
  const weeks = (extras.weeks ?? [])
    .map((week, index) => ({ ...week, place: index + 1 }))
    .filter((week) => week.days > 0 && week.kind !== '');
  if (!times && weeks.length === 0) return null;
  return (
    <div className="cup-extras">
      {times && (
        <>
          <p className="cup-extras__title">{t('cup.extras.title')}</p>
          <table className="cup-extras__table">
            <thead>
              <tr>
                <th scope="col">{t('cup.extras.place')}</th>
                <th scope="col">{t('cup.extras.everyone')}</th>
                <th scope="col">{t('cup.extras.paying')}</th>
              </tr>
            </thead>
            <tbody>
              {[1, 2, 3].map((place) => (
                <tr key={place}>
                  <th scope="row">{t(`cup.place${place}` as MessageKey)}</th>
                  <td>{cellText(cup, place, 1, 1, 1, t)}</td>
                  <td>{cellText(cup, place, times.money, times.cases, times.stars, t)}</td>
                </tr>
              ))}
            </tbody>
          </table>
          <p className="row__meta row__meta--wrap">{t('cup.extras.note')}</p>
        </>
      )}
      {weeks.length > 0 && (
        <>
          <p className="cup-extras__title">{t('cup.extras.weeksTitle')}</p>
          <ul className="cup-extras__weeks">
            {weeks.map((week) => (
              <li key={week.place}>
                {t(week.days === 7 ? 'cup.extras.weekOne' : 'cup.extras.weekDays')
                  .replace('{place}', t(`cup.place${week.place}` as MessageKey))
                  .replace('{kind}', week.kind === 'supporter' ? 'Supporter+' : 'Supporter')
                  .replace('{n}', String(week.days))}
              </li>
            ))}
          </ul>
          <p className="row__meta row__meta--wrap">{t('cup.extras.weeksNote')}</p>
        </>
      )}
    </div>
  );
}
