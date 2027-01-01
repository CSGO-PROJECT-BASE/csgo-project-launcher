// Recent form as squares.

import type { TeamMatch } from '../bridge/types';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import './TeamFormPips.css';

const RESULT_KEYS: Record<'W' | 'L' | 'T', MessageKey> = { W: 'tm.form.win', L: 'tm.form.loss', T: 'tm.form.tie' };
const LETTER_KEYS: Record<'W' | 'L' | 'T', MessageKey> = { W: 'tm.form.letterW', L: 'tm.form.letterL', T: 'tm.form.letterT' };

/**
 * Recent form as a row of pips: one square per match, oldest on the left, so
 * a streak reads left-to-right the way a sentence does. Two sources, same
 * mark: the leaderboard sends a bare "WLWWT" string (five letters, no
 * detail), the stats tab sends the matches themselves and gets a tooltip
 * with the score, the opponent, the map and the date on every pip.
 */
export function TeamFormPips({
  matches,
  form,
  summary = false,
}: {
  /** Oldest first. Wins the tooltip when present. */
  matches?: TeamMatch[];
  /** Oldest first: "WLWWT". Used when `matches` is absent. */
  form?: string;
  /** Appends "last N: 3W–2L" after the pips. */
  summary?: boolean;
}) {
  const t = useT();
  const results: { key: string; result: 'W' | 'L' | 'T'; title: string }[] = matches
    ? matches.map((match) => ({
        key: match.matchId,
        result: match.result,
        title: pipTitle(match, t),
      }))
    : Array.from(form ?? '').map((letter, index) => ({
        key: `${index}-${letter}`,
        result: letter === 'W' ? 'W' : letter === 'L' ? 'L' : 'T',
        title: t(RESULT_KEYS[letter === 'W' ? 'W' : letter === 'L' ? 'L' : 'T']),
      }));

  if (results.length === 0) {
    return <span className="form-pips form-pips--empty row__meta">{t('tm.form.none')}</span>;
  }

  const wins = results.filter((entry) => entry.result === 'W').length;
  const losses = results.filter((entry) => entry.result === 'L').length;
  const ties = results.length - wins - losses;

  return (
    <span className="form-pips" aria-label={t(ties ? 'tm.form.ariaTies' : 'tm.form.aria')
        .replace('{n}', String(results.length))
        .replace('{w}', String(wins))
        .replace('{l}', String(losses))
        .replace('{t}', String(ties))}>
      {results.map((entry) => (
        <span
          key={entry.key}
          className={`form-pip form-pip--${entry.result.toLowerCase()}`}
          title={entry.title}
        >
          {t(LETTER_KEYS[entry.result])}
        </span>
      ))}
      {summary && (
        <span className="form-pips__summary row__meta">
          {t(ties ? 'tm.form.summaryTies' : 'tm.form.summary')
            .replace('{n}', String(results.length))
            .replace('{w}', String(wins))
            .replace('{l}', String(losses))
            .replace('{t}', String(ties))}
        </span>
      )}
    </span>
  );
}

function pipTitle(match: TeamMatch, t: (key: MessageKey) => string): string {
  const when = new Date(match.playedAt * 1000).toLocaleString(undefined, {
    day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit',
  });
  const flags = [
    match.source === 'major' ? t('nav.major') : match.source === 'challenge' ? t('tm.form.flagChallenge') : '',
    match.farmed ? t('tm.form.flagFarmed') : '',
    match.voided ? t('tm.form.flagVoided') : '',
  ].filter(Boolean).join(', ');
  const headline = t('tm.form.pipTitle')
    .replace('{result}', t(RESULT_KEYS[match.result]))
    .replace('{score}', `${match.roundsFor}-${match.roundsAgainst}`)
    .replace('{opponent}', `[${match.opponentTag}] ${match.opponentName}`);
  return `${headline} · ${match.map} · ${when}${flags ? ` · ${flags}` : ''}`;
}
