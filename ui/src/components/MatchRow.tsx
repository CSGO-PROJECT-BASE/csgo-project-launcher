import { useState } from 'react';

import { mapImageUrl, mapThumbnailUrl } from '../assets';
import { MatchDetail } from './MatchDetail';
import type { RecentMatch } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { teamMatchTag } from '../teamMatchTag';
import './MatchRow.css';

/**
 * One scored map.
 *
 * Was inside Play.tsx. It moved here for the reason draw_match_row's own
 * comment gives on the native side -- "shared verbatim by the profile page and
 * the Play page so the two views can never drift apart" -- which became true of
 * this component the moment the profile page needed the same row.
 *
 * The row is a button: pressing it opens the map's full scoreboard
 * (MatchDetail) underneath -- both sides, every player's line, the rating
 * changes -- and pressing again closes it.
 */
export function MatchRow({ match }: { match: RecentMatch }) {
  const t = useT();
  const [open, setOpen] = useState(false);
  const decided = match.roundsWon !== match.roundsLost;
  const won = match.roundsWon > match.roundsLost;
  const outcome = !decided ? 'tie' : won ? 'win' : 'loss';
  // When it was played, in the player's own language and clock: "4 Oct, 02:11",
  // with the year added once the match is from an earlier year.
  const playedAt = match.timestamp > 0 ? new Date(match.timestamp * 1000) : null;
  const when = playedAt
    ? playedAt.toLocaleString(undefined, {
        day: 'numeric',
        month: 'short',
        year: playedAt.getFullYear() === new Date().getFullYear() ? undefined : 'numeric',
        hour: '2-digit',
        minute: '2-digit',
      })
    : '';
  // Art is only shipped for the standard pool. A community map, or a row the
  // host recorded before it tracked maps at all, gets the neutral plate the
  // GDI row falls back to -- which keeps the columns aligned instead of
  // shifting every other row left.
  const [artFailed, setArtFailed] = useState(false);
  const showArt = match.art !== '' && !artFailed;
  // The small thumbnail when there is one; if it is missing or fails, the
  // full picture, and only if that fails too, the plate.
  const thumbnail = match.art !== '' ? mapThumbnailUrl(match.art) : '';
  const [thumbnailFailed, setThumbnailFailed] = useState(false);
  const artSrc = thumbnail !== '' && !thumbnailFailed ? thumbnail : mapImageUrl(match.art);
  return (
    <li className={`match match--${outcome}${open ? ' match--open' : ''}`}>
      <button
        type="button"
        className="match__row"
        aria-expanded={open}
        title={open ? t('prf.match.hide') : t('prf.match.show')}
        onClick={() => setOpen((value) => !value)}
      >
      <span className="match__thumb" aria-hidden="true">
        {showArt ? (
          <img
            src={artSrc}
            alt=""
            // A long history is mostly off screen; fetch a picture when its row is near.
            loading="lazy"
            decoding="async"
            onError={() => (artSrc === thumbnail ? setThumbnailFailed(true) : setArtFailed(true))}
          />
        ) : (
          <span className="match__thumb-fallback">{match.mapLabel.slice(0, 1) || '?'}</span>
        )}
      </span>
      <span className="match__map">
        {/* The name gives way before the "Wingman" tag does (8 Oct 2026). */}
        <span className="match__map-name">{match.mapLabel || t('match.unknownMap')}</span>
        {/* Wingman has its own rating, so its rating change is marked as
            Wingman's rather than read as a competitive one. */}
        {match.mode === 'wingman' && <span className="match__mode">{t('match.wingmanTag')}</span>}
        {/* A team map moved no rating, so it is marked as such: before the
            new League, a match of the old League; since, a Major
            match (24 Dec 2026, teamMatchTag.ts). */}
        {match.mode === 'league' && <span className="match__mode">{t(teamMatchTag(match.timestamp))}</span>}
        {match.mode === 'cup' && <span className="match__mode">{t('match.cupTag')}</span>}
        {/* In the map cell since 29 Nov 2026. As its own column it was only
            there on some rows, so those rows' dates and scores sat further
            left than the rows around them. */}
        {match.disconnected && <span className="match__flag">{t('prf.match.leftEarly')}</span>}
      </span>
      <span className="match__when">{when}</span>
      <span className="match__score">
        {match.roundsWon} - {match.roundsLost}
      </span>
      {/* Each figure with a small word under it, inside the row's own
          height (8 Oct 2026): "27 / 18" and "+24" said nothing about what
          they were. */}
      <span className="match__kd" title={t('st.col.kd')}>
        <span className="match__figure">
          {match.kills} / {match.deaths}
        </span>
        <span className="match__caption">{t('match.row.kd')}</span>
      </span>
      <span className="match__delta" title={match.eloDelta === null ? undefined : t('match.col.srChange')}>
        {match.eloDelta === null ? (
          // Placements: the Elo host withholds the rating rather than sending a
          // zero, and this says which it is instead of showing a dash for both.
          // Only a real placement match says so. Anything else with no rating
          // change (a League map) shows a dash.
          <span className="match__placement">{match.placement ? t('match.placement') : '—'}</span>
        ) : (
          <>
            {/* 6 Dec 2026: a moderator gave this map's loss back (a crash in
                the final round, say). The loss is crossed out so the row
                still matches the player's rating. */}
            {/* 6 Dec 2026: a negative amount is rating taken back -- the
                player queued with somebody later banned for cheating. */}
            <span
              className={`match__figure ${match.eloDelta >= 0 ? 'match__delta--up' : 'match__delta--down'}${(match.givenBack ?? 0) !== 0 ? ' match__delta--given' : ''}`}
              title={
                (match.givenBack ?? 0) > 0
                  ? t('match.givenBackTitle')
                  : (match.givenBack ?? 0) < 0
                    ? t('match.takenBackTitle')
                    : undefined
              }
            >
              {match.eloDelta >= 0 ? '+' : ''}
              {match.eloDelta}
            </span>
            <span className="match__caption">
              {(match.givenBack ?? 0) > 0
                ? t('match.givenBack')
                : (match.givenBack ?? 0) < 0
                  ? t('match.takenBack')
                  : t('match.col.sr')}
            </span>
          </>
        )}
      </span>
      <span className="match__chevron" aria-hidden="true">{open ? '▴' : '▾'}</span>
      </button>
      {open && <MatchDetail matchId={match.matchId} />}
    </li>
  );
}
