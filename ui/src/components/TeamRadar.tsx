import type { TeamMapAxis } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { mapThumbnailUrl } from '../assets';
import './TeamRadar.css';

/** Below this many games on a map the win rate is noise, not a stat. */
const MIN_GAMES = 3;

/**
 * Win rate per map as a radar. The axes are the host's ACTIVE map pool in
 * pool order, so two teams' charts line up, plus any off-pool map the team
 * has a result on (a map that left the pool mid-season) at the end.
 *
 * A map with fewer than three games is drawn hollow and labelled "n/a
 * (x games)" rather than plotted: one win on Vertigo is not a 100% Vertigo
 * team, and a chart that said so would be read as one. Those axes pull the
 * polygon to the centre, which is the honest shape of "no data".
 */
export function TeamRadar({ maps }: { maps: TeamMapAxis[] }) {
  const t = useT();
  if (maps.length < 3) {
    return (
      <p className="row__meta">
        {maps.length === 0 ? t('tm.radar.empty') : t('tm.radar.tooFew')}
      </p>
    );
  }

  // 15 Nov 2026: a chart with every dot stuck in the middle looked broken.
  // Until three maps have enough games to plot, each map is a tile instead:
  // its picture, the games so far and a bar filling towards three.
  const knownMaps = maps.filter((axis) => axis.games >= MIN_GAMES).length;
  if (knownMaps < 3) {
    return (
      <div className="teamradar teamradar--tiles">
        <p className="row__meta row__meta--wrap teamradar__legend">
          {t('tm.radar.gridLead').replace('{n}', String(MIN_GAMES))}
        </p>
        <ul className="teamradar__tiles cs-stagger">
          {maps.map((axis) => {
            const known = axis.games >= MIN_GAMES;
            const thumb = mapThumbnailUrl(axis.engine.toLowerCase().replace(/^de_/, ''));
            const filled = Math.min(axis.games, MIN_GAMES) / MIN_GAMES;
            return (
              <li
                key={axis.engine}
                className={`teamradar__tile${axis.games > 0 ? ' teamradar__tile--played' : ''}`}
              >
                <span className="teamradar__tile-art" aria-hidden="true">
                  {thumb && <img src={thumb} alt="" draggable={false} />}
                </span>
                <span className="teamradar__tile-name">
                  {axis.map}
                  {axis.inPool ? '' : ' †'}
                </span>
                <span className="teamradar__tile-figure">
                  {known
                    ? `${Math.round((axis.wins / axis.games) * 100)}%`
                    : t(axis.games === 1 ? 'tm.radar.games.one' : 'tm.radar.games.other').replace(
                        '{n}',
                        String(axis.games),
                      )}
                </span>
                {axis.games > 0 && (
                  <span className="teamradar__tile-record">
                    {t('tm.record')
                      .replace('{w}', String(axis.wins))
                      .replace('{l}', String(axis.games - axis.wins))}
                  </span>
                )}
                <span
                  className="teamradar__tile-bar"
                  role="progressbar"
                  aria-valuemin={0}
                  aria-valuemax={MIN_GAMES}
                  aria-valuenow={Math.min(axis.games, MIN_GAMES)}
                  aria-label={axis.map}
                >
                  <span style={{ width: `${filled * 100}%` }} />
                </span>
              </li>
            );
          })}
        </ul>
        {maps.some((axis) => !axis.inPool) && (
          <p className="row__meta row__meta--wrap teamradar__legend">† {t('tm.radar.offPool')}</p>
        )}
      </div>
    );
  }

  const size = 300;
  const centre = size / 2;
  const radius = 100;
  const labelRadius = radius + 28;
  // Room either side for the map names, which are anchored at the end of
  // each spoke and run outwards. Inside the viewBox rather than spilling out
  // of the SVG, so the chart never draws over the panel around it.
  const labelPad = 56;
  const angleFor = (index: number) => (Math.PI * 2 * index) / maps.length - Math.PI / 2;
  const point = (index: number, value: number) => ({
    x: centre + Math.cos(angleFor(index)) * radius * value,
    y: centre + Math.sin(angleFor(index)) * radius * value,
  });

  const values = maps.map((axis) => (axis.games >= MIN_GAMES ? axis.wins / axis.games : 0));
  const polygon = values.map((value, index) => {
    const { x, y } = point(index, value);
    return `${x.toFixed(1)},${y.toFixed(1)}`;
  }).join(' ');

  return (
    <div className="teamradar">
      <svg className="teamradar__svg" viewBox={`${-labelPad} 0 ${size + labelPad * 2} ${size}`} role="img" aria-label={t('tm.radar.aria')}>
        {[0.25, 0.5, 0.75, 1].map((ring) => (
          <polygon
            key={ring}
            className="teamradar__ring"
            points={maps.map((_, index) => {
              const { x, y } = point(index, ring);
              return `${x.toFixed(1)},${y.toFixed(1)}`;
            }).join(' ')}
          />
        ))}
        {maps.map((axis, index) => {
          const tip = point(index, 1);
          return (
            <line
              key={axis.engine}
              className={`teamradar__axis${axis.inPool ? '' : ' teamradar__axis--off-pool'}`}
              x1={centre}
              y1={centre}
              x2={tip.x}
              y2={tip.y}
            />
          );
        })}
        <polygon className="teamradar__area" points={polygon} />
        {maps.map((axis, index) => {
          const known = axis.games >= MIN_GAMES;
          const { x, y } = point(index, values[index] ?? 0);
          return (
            <circle
              key={axis.engine}
              className={`teamradar__dot${known ? '' : ' teamradar__dot--hollow'}`}
              cx={x}
              cy={y}
              r={4}
            >
              <title>
                {known
                  ? `${axis.map}: ${Math.round((axis.wins / axis.games) * 100)}% (${t('tm.record').replace('{w}', String(axis.wins)).replace('{l}', String(axis.games - axis.wins))})`
                  : `${axis.map}: ${t('tm.radar.tooFewTitle').replace('{n}', String(axis.games))}`}
              </title>
            </circle>
          );
        })}
        {maps.map((axis, index) => {
          const angle = angleFor(index);
          const x = centre + Math.cos(angle) * labelRadius;
          const y = centre + Math.sin(angle) * labelRadius;
          const cos = Math.cos(angle);
          const anchor = cos > 0.3 ? 'start' : cos < -0.3 ? 'end' : 'middle';
          const known = axis.games >= MIN_GAMES;
          return (
            <text key={axis.engine} className="teamradar__label" x={x} y={y} textAnchor={anchor}>
              <tspan x={x} dy="-0.2em">{axis.map}{axis.inPool ? '' : ' †'}</tspan>
              <tspan x={x} dy="1.15em" className={`teamradar__value${known ? '' : ' teamradar__value--na'}`}>
                {/* "2 games" instead of "n/a (2)"; the legend says why there is no win rate (8 Oct 2026). */}
                {known
                  ? `${Math.round((axis.wins / axis.games) * 100)}%`
                  : t(axis.games === 1 ? 'tm.radar.games.one' : 'tm.radar.games.other').replace('{n}', String(axis.games))}
              </tspan>
            </text>
          );
        })}
      </svg>
      <p className="row__meta row__meta--wrap teamradar__legend">
        {t('tm.radar.legendWords').replace('{n}', String(MIN_GAMES))}
        {maps.some((axis) => !axis.inPool) && ` † ${t('tm.radar.offPool')}`}
      </p>
    </div>
  );
}
