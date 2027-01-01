import { Panel } from './Panel';
import { skillGrade } from '../analysis';
import type { SkillId, SkillRating } from '../analysis';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import './SkillRatings.css';

/**
 * Skill ratings (5 Oct 2026): aim, utility, positioning, trading, opening
 * duels and clutches, each out of 100, where 100 is the level of the very
 * best pro players. The sums are in analysis.ts (skillRatings); this file
 * only draws them.
 *
 *   SkillRadarPanel  the graph on the Overview tab: the player's shape, the
 *                    shape of whoever they are compared with behind it, and
 *                    the six ratings listed beside it. Pressing a rating
 *                    opens the tab that explains it.
 *   SkillCard        one rating in full, at the top of its own tab: the
 *                    figures it is made of, each with the pro mark beside it.
 *
 * Colours follow the one rule used everywhere on the page: green is good,
 * blue is alright, red needs work.
 */

const RADAR = { size: 300, centre: 150, radius: 104 };

function vertex(index: number, count: number, fraction: number): { x: number; y: number } {
  // The first rating points straight up; the rest follow clockwise.
  const angle = (index / count) * Math.PI * 2 - Math.PI / 2;
  return {
    x: RADAR.centre + Math.cos(angle) * RADAR.radius * fraction,
    y: RADAR.centre + Math.sin(angle) * RADAR.radius * fraction,
  };
}

function points(fractions: readonly number[]): string {
  return fractions
    .map((fraction, index) => {
      const at = vertex(index, fractions.length, fraction);
      return `${at.x.toFixed(1)},${at.y.toFixed(1)}`;
    })
    .join(' ');
}

const tone = (score: number | null) => {
  const grade = skillGrade(score);
  return grade ? ` grade--${grade}` : '';
};

export function SkillRadarPanel({
  ratings,
  others,
  whoLabel,
  othersLabel,
  onOpen,
}: {
  /** The player's six ratings. */
  ratings: SkillRating[];
  /** The same six for whoever they are measured against, when there are enough maps behind them. */
  others?: SkillRating[];
  /** "You", or the player's name. */
  whoLabel: string;
  /** "Community average", "B rank average". */
  othersLabel: string;
  /** Opens the tab that explains a rating. */
  onOpen: (id: SkillId) => void;
}) {
  const t = useT();
  const count = ratings.length;
  const any = ratings.some((rating) => rating.score !== null);
  const mine = ratings.map((rating) => (rating.score ?? 0) / 100);
  const theirs = others && others.some((rating) => rating.score !== null) ? others.map((rating) => (rating.score ?? 0) / 100) : null;
  const otherScore = (id: SkillId) => others?.find((rating) => rating.id === id)?.score ?? null;
  return (
    <Panel title={t('st.skill.title')} subtitle={t('st.skill.subtitle')}>
      {!any ? (
        <p className="empty-state__detail">{t('st.style.needMore')}</p>
      ) : (
        <div className="skill">
          <div className="skill__chart">
            <div className="skill__radar">
              <svg className="skill__svg" viewBox={`0 0 ${RADAR.size} ${RADAR.size}`} role="img" aria-label={t('st.skill.title')}>
                {[0.25, 0.5, 0.75, 1].map((ring) => (
                  <polygon
                    key={ring}
                    className={`skill__ring${ring === 1 ? ' skill__ring--pro' : ''}`}
                    points={points(Array.from({ length: count }, () => ring))}
                  />
                ))}
                {ratings.map((rating, index) => {
                  const outer = vertex(index, count, 1);
                  return (
                    <line key={rating.id} className="skill__spoke" x1={RADAR.centre} y1={RADAR.centre} x2={outer.x} y2={outer.y} />
                  );
                })}
                {theirs && <polygon className="skill__shape skill__shape--others" points={points(theirs)} />}
                <polygon className="skill__shape" points={points(mine)} />
                {ratings.map((rating, index) => {
                  if (rating.score === null) return null;
                  const at = vertex(index, count, mine[index]!);
                  return <circle key={rating.id} className="skill__dot" cx={at.x} cy={at.y} r={4} />;
                })}
              </svg>
              <div className="skill__labels" aria-hidden="true">
                {ratings.map((rating, index) => {
                  const at = vertex(index, count, 1.25);
                  return (
                    <span
                      key={rating.id}
                      className="skill__label"
                      style={{ left: `${(at.x / RADAR.size) * 100}%`, top: `${(at.y / RADAR.size) * 100}%` }}
                    >
                      {t(rating.label)}
                      <strong className={tone(rating.score)}>{rating.score ?? '—'}</strong>
                    </span>
                  );
                })}
              </div>
            </div>
            <p className="pkey skill__key">
              <span className="pkey__item skill__key-you">{whoLabel}</span>
              {theirs && <span className="pkey__item skill__key-others">{othersLabel}</span>}
              <span className="pkey__item skill__key-pro">{t('st.skill.pro')} (100)</span>
            </p>
          </div>

          <div className="skill__list">
            {ratings.map((rating) => {
              const other = otherScore(rating.id);
              return (
                <button key={rating.id} type="button" className="skill__row" onClick={() => onOpen(rating.id)}>
                  <span className="skill__name">{t(rating.label)}</span>
                  <span className="skill__bar" aria-hidden="true">
                    {rating.score !== null && (
                      <span
                        className={`skill__fill skill__fill--${skillGrade(rating.score)}`}
                        style={{ width: `${Math.max(2, rating.score)}%` }}
                      />
                    )}
                    {other !== null && <span className="skill__mark" style={{ left: `${other}%` }} />}
                  </span>
                  <span className={`skill__score${tone(rating.score)}`}>{rating.score ?? '—'}</span>
                  <span className="skill__note">
                    {rating.score === null
                      ? t('st.skill.needMore')
                      : other !== null
                        ? `${othersLabel} ${other}`
                        : ''}
                  </span>
                </button>
              );
            })}
            <p className="skill__foot">{t('st.skill.note')}</p>
          </div>
        </div>
      )}
    </Panel>
  );
}

export function SkillCard({
  rating,
  other,
  othersLabel,
}: {
  rating: SkillRating | undefined;
  /** The same rating for whoever the player is measured against. */
  other?: SkillRating;
  othersLabel: string;
}) {
  const t = useT();
  if (!rating) return null;
  const text = (key: MessageKey, n?: number) => (n === undefined ? t(key) : t(key).replace('{n}', String(n)));
  return (
    <Panel
      title={t(rating.label)}
      subtitle={t('st.skill.cardSub')}
      actions={
        <span className="skillcard__score">
          <strong className={tone(rating.score)}>{rating.score ?? '—'}</strong>
          <span className="overline">/ 100</span>
        </span>
      }
    >
      {rating.score === null && <p className="empty-state__detail skillcard__none">{t('st.skill.needMore')}</p>}
      <div className="skillcard__rows">
        {rating.parts.map((part) => (
          <div className="skillcard__row" key={`${part.label}-${part.n ?? ''}`}>
            <span className="skillcard__label">{text(part.label, part.n)}</span>
            <span className={`skillcard__value${part.plain ? '' : tone(part.score)}`}>{part.value}</span>
            <span className="skill__bar" aria-hidden="true">
              {part.score !== null && (
                <span
                  className={`skill__fill${part.plain ? '' : ` skill__fill--${skillGrade(part.score)}`}`}
                  style={{ width: `${Math.max(2, part.score)}%` }}
                />
              )}
            </span>
            <span className="skillcard__pro">
              {t('st.skill.pro')} {part.pro}
            </span>
          </div>
        ))}
      </div>
      {other && other.score !== null && (
        <p className="skillcard__others">
          {othersLabel} <strong>{other.score}</strong> / 100
        </p>
      )}
    </Panel>
  );
}
