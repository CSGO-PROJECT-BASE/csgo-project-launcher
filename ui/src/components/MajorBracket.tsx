import { Fragment } from 'react';

import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './MajorBracket.css';

/** One side of a bracket match. Empty name = TBD. */
export interface BracketSlot {
  teamId?: string;
  name?: string;
  tag?: string;
  seed?: number;
  score?: number;
  winner?: boolean;
}

export interface BracketMatch {
  id: string;
  a: BracketSlot;
  b: BracketSlot;
  /** "Sat 19:00" or "TBD". */
  when?: string;
  /** scheduled | live | done | forfeit. */
  state?: string;
}

export interface BracketRound {
  title: string;
  matches: BracketMatch[];
}

/**
 * A single-elimination bracket drawn as columns: quarter-finals, semi-finals,
 * final. Every slot that has no team yet reads "TBD", so the same component
 * draws the empty bracket before the season ends, the seeded one after, and
 * the finished one with scores and winners. Fewer than eight qualified
 * teams shrink it (byes) -- the host decides the shape, this only draws
 * whatever rounds it is given.
 */
export function MajorBracket({ rounds }: { rounds: BracketRound[] }) {
  const t = useT();
  return (
    <div className="bracket" role="table" aria-label={t('tm.major.bracketAria')}>
      {rounds.map((round, roundIndex) => (
        <div key={round.title} className="bracket__round">
          <p className="overline bracket__title">{round.title}</p>
          <div className="bracket__matches">
            {round.matches.map((match) => (
              <Fragment key={match.id}>
                <div className={`bracket__match${match.state ? ` bracket__match--${match.state}` : ''}`}>
                  <Slot slot={match.a} />
                  <Slot slot={match.b} />
                  <span className="bracket__when row__meta">{match.when ?? t('tm.major.tbd')}</span>
                </div>
                {roundIndex < rounds.length - 1 && <span className="bracket__link" aria-hidden="true" />}
              </Fragment>
            ))}
          </div>
        </div>
      ))}
    </div>
  );
}

function Slot({ slot }: { slot: BracketSlot }) {
  const t = useT();
  const empty = !slot.name;
  return (
    <div className={`bracket__slot${empty ? ' bracket__slot--empty' : ''}${slot.winner ? ' bracket__slot--winner' : ''}`}>
      <span className="bracket__seed">{slot.seed ? `#${slot.seed}` : ''}</span>
      <span className="bracket__name">{empty ? t('tm.major.tbd') : `[${slot.tag}] ${slot.name}`}</span>
      <span className="bracket__score">{slot.score ?? ''}</span>
    </div>
  );
}

/** The eight-team shape with nothing filled in: what the tab shows before the season ends. */
export function emptyBracket(t: (key: MessageKey) => string): BracketRound[] {
  const pair = (id: string, seedA: number, seedB: number): BracketMatch => ({
    id,
    a: { seed: seedA },
    b: { seed: seedB },
  });
  return [
    { title: t('tm.major.quarterFinals'), matches: [pair('qf1', 1, 8), pair('qf2', 4, 5), pair('qf3', 2, 7), pair('qf4', 3, 6)] },
    { title: t('tm.major.semiFinals'), matches: [{ id: 'sf1', a: {}, b: {} }, { id: 'sf2', a: {}, b: {} }] },
    { title: t('tm.major.final'), matches: [{ id: 'f', a: {}, b: {} }] },
  ];
}
