import { useEffect, useRef, useState } from 'react';

import { bridge } from '../bridge/bridge';
import { drawClipIntroCard } from '../clipCard';
import { applyClipVolume, rememberClipVolume } from '../clipVolume';
import type { AnalysisHighlight, ClipStatus, Perks } from '../analysis';
import { useT } from '../i18n/i18n';
import { explainRecordingError } from '../recordingErrors';
import { openShop } from '../membership';
import './MatchClipBar.css';

/**
 * "Make a video clip", at the top of a match's page, above the scoreboard
 * (7 Oct 2026).
 *
 * The button used to sit in the Review tab of the analysis at the bottom of
 * the page, where hardly anyone found it. It is shown to the viewer on every
 * match they played. The clip is made from their own recording of the match
 * on this PC, in the background; once it is there the button becomes Watch,
 * which plays it right here.
 *
 * Who may make clips is the owners' switch (Admin, Donator perks): members
 * and staff, everyone, or nobody. When it is nobody the bar is not drawn at
 * all; when it is members, everyone else sees what it is and that it comes
 * with a membership.
 */
export function MatchClipBar({
  matchId,
  map,
  endedAt,
  you,
  name,
  demo,
  intro,
}: {
  /** The match, for the headline from its analysis. Absent for a recording from the Demos page. */
  matchId?: string;
  map: string;
  /** When the map ended (unix seconds), for finding the viewer's own recording of it. */
  endedAt: number;
  /** The viewer's Steam id. */
  you?: string;
  /** The viewer's launcher name, for the clip's title card. */
  name: string;
  /**
   * 10 Nov 2026, the Demos page: one recording by its place in the game's
   * csgo folder (demos/list). The clip is made from it, and the player is
   * looked for in it by Steam account and then by username.
   */
  demo?: string;
  /** The line shown before a clip is made, in place of "this match". */
  intro?: string;
}) {
  // Which recording the clip is made from: one named by the Demos page, or
  // the viewer's own recording of this match.
  const where = demo ? { demo } : { map, endedAt };
  const t = useT();
  const [perks, setPerks] = useState<Perks | null>(null);
  // Counted up to read the perks again (after a clip is made, so the free
  // clips left today is right).
  const [perksAgain, setPerksAgain] = useState(0);
  useEffect(() => {
    let current = true;
    bridge
      .invoke('profile/perks')
      .then((answer) => {
        if (current) setPerks(answer);
      })
      .catch(() => {
        if (current) setPerks({ staff: false, supporter: false, role: 'player' });
      });
    return () => {
      current = false;
    };
  }, [perksAgain]);
  // A launcher from before the switch does not say: then it is staff and members.
  const unlocked = perks !== null && (perks.mayClip ?? (perks.staff || perks.supporter));
  const off = perks?.clips === 'off';
  // 19 Nov 2026, free and paid limits: free clips left today (-1 or absent:
  // as many as they like).
  const clipsLeft = perks?.clipsLeft ?? -1;
  const usedUp = unlocked && clipsLeft === 0;

  // What the highlight is, from the match analysis, for the headline. The
  // clip does not wait for it: it is found again in the viewer's own
  // recording when the button is pressed.
  const [best, setBest] = useState<AnalysisHighlight | null>(null);
  useEffect(() => {
    let current = true;
    setBest(null);
    if (!matchId) return;
    bridge
      .invoke('matches/analysis', { matchId })
      .then((answer) => {
        if (!current || !answer.ok) return;
        setBest(answer.analysis?.players.find((player) => player.steamId === you)?.highlight ?? null);
      })
      .catch(() => undefined);
    return () => {
      current = false;
    };
  }, [matchId, you]);

  // The clip: started here, then asked about every two seconds while the
  // game films out of sight and the video is made.
  const [status, setStatus] = useState<ClipStatus | null>(null);
  const [error, setError] = useState<string | null>(null);
  const busy = status !== null && (status.state === 'working' || status.state === 'filming' || status.state === 'encoding');
  // 7 Oct 2026: which match this bar is about, counted up each time it
  // changes, and whether the clip being made was started from THIS bar.
  // Answers that belong to the match the bar was showing before are ignored;
  // they used to put the previous match's progress, or its finished video,
  // on the next match's bar.
  const showing = useRef(0);
  const startedHere = useRef(false);
  const [lookAgain, setLookAgain] = useState(0);
  useEffect(() => {
    if (!busy) return;
    const mine = showing.current;
    const timer = setInterval(() => {
      bridge
        .invoke('clips/status')
        .then((answer) => {
          if (showing.current !== mine) return;
          if (startedHere.current || answer.state === 'working' || answer.state === 'filming' || answer.state === 'encoding') {
            setStatus(answer);
            return;
          }
          // A clip started somewhere else has finished (or failed). It is not
          // this match's news: go back to idle and look for this match's own
          // video again, in case that was it.
          setStatus(null);
          setLookAgain((value) => value + 1);
        })
        .catch(() => undefined);
    }, 2000);
    return () => clearInterval(timer);
  }, [busy]);

  // The finished video, once there is one: made just now, or found on this
  // PC from an earlier visit. `playing` is its address while it is shown.
  const [file, setFile] = useState('');
  const [playing, setPlaying] = useState('');
  useEffect(() => {
    showing.current += 1;
    startedHere.current = false;
    setFile('');
    setStatus(null);
    setError(null);
    setPlaying('');
    if (!unlocked) return;
    let current = true;
    // 7 Oct 2026: is a clip being made right now? Asked once when the bar
    // appears. Without it, leaving a match while its clip was being made and
    // coming back showed "Make clip" again, ready to be pressed a second time.
    bridge
      .invoke('clips/status')
      .then((answer) => {
        if (!current) return;
        if (answer.state === 'working' || answer.state === 'filming' || answer.state === 'encoding') setStatus(answer);
      })
      .catch(() => undefined);
    return () => {
      current = false;
    };
  }, [map, endedAt, demo, unlocked]);
  useEffect(() => {
    if (!unlocked) return;
    let current = true;
    bridge
      .invoke('clips/existing', where)
      .then((found) => {
        if (current) setFile(found.file);
      })
      .catch(() => undefined);
    return () => {
      current = false;
    };
  }, [map, endedAt, demo, unlocked, lookAgain]);
  useEffect(() => {
    if (status?.state === 'done' && status.file.toLowerCase().endsWith('.mp4')) setFile(status.file);
    if (status?.state === 'done' && startedHere.current) {
      bridge.forget('profile/perks');
      setPerksAgain((value) => value + 1);
    }
  }, [status]);

  // Watching plays the video right here, from the address the launcher gives
  // the clips folder. When that cannot be had (an older launcher), it opens
  // in the player's usual video player as before.
  const watch = () => {
    setError(null);
    const fileName = file.split(/[\\/]/).pop() ?? '';
    bridge
      .invoke('clips/player')
      .then((player) => {
        if (!player.base || !fileName) throw new Error('no player');
        setPlaying(`${player.base}${encodeURIComponent(fileName)}?v=${Date.now()}`);
      })
      .catch(() => {
        bridge.invoke('clips/open', where).catch((reason: unknown) => {
          setFile('');
          setError(reason instanceof Error ? reason.message : String(reason));
        });
      });
  };

  // Asks the launcher to make the clip.
  const make = () => {
    setError(null);
    setPlaying('');
    setStatus({ state: 'working', message: '', file: '' });
    startedHere.current = true;
    const mine = showing.current;
    // First, what the highlight is in the player's OWN recording: that is
    // what gets filmed, so that is what the title card must say. A card that
    // cannot be drawn is left out; the clip is still made.
    bridge
      .invoke('clips/find', where)
      .then((found) =>
        drawClipIntroCard({
          name,
          map,
          kind: found.kind,
          kills: found.kills,
          versus: found.versus || undefined,
          round: found.round,
          title: found.title || undefined,
          tags: found.tags,
        }).catch(() => ''),
      )
      .then((card) => bridge.invoke('clips/make', card ? { ...where, card } : where))
      .then((answer) => {
        if (showing.current === mine) setStatus(answer);
      })
      .catch((reason: unknown) => {
        if (showing.current !== mine) return;
        startedHere.current = false;
        setStatus(null);
        setError(explainRecordingError(reason instanceof Error ? reason.message : String(reason), t));
      });
  };

  if (perks === null || off) return null;

  const headline = best?.title
    ? best.title
    : best
      ? t(best.kind === 'ace' ? 'an.best.ace' : best.kind === 'clutch' ? 'an.best.clutch' : 'an.best.multi')
          .replace('{n}', String(best.kills))
          .replace('{x}', String(best.versus ?? 0))
      : '';
  const failed = status?.state === 'failed' || error !== null;
  const freeLeft = clipsLeft > 0 ? ` ${t(clipsLeft === 1 ? 'cb.leftOne' : 'cb.left').replace('{n}', String(clipsLeft))}` : '';
  const line = !unlocked
    ? t('cb.locked')
    : error
      ? error
      : status === null || status.state === 'idle'
        ? usedUp
          ? t('cb.usedUp')
          : file
            ? `${t('cb.where')}${freeLeft}`
            : `${t('an.clip.note')}${freeLeft}`
        : status.state === 'working'
          ? t('an.clip.working')
          : status.state === 'filming'
            ? (status.percent ?? 0) > 0
              ? t('an.clip.filming').replace('{n}', String(status.percent))
              : t('an.clip.preparing')
            : status.state === 'encoding'
              ? t('an.clip.encoding')
              : status.state === 'done'
                ? status.file.toLowerCase().endsWith('.mp4')
                  ? t('cb.where')
                  : `${t('an.clip.frames')} ${status.file}`
                : explainRecordingError(status.message, t);

  return (
    <div className={`clipbar${unlocked ? '' : ' clipbar--locked'}`}>
      <div className="clipbar__row">
        <div className="clipbar__text">
          <p className="overline clipbar__label">{t('cb.title')}</p>
          <p className="clipbar__title">
            {headline
              ? `${headline} · ${t('an.rounds.round').replace('{n}', String(best?.round ?? 0))}`
              : (intro ?? t('cb.intro'))}
          </p>
          <p className={`row__meta row__meta--wrap clipbar__line${failed && unlocked ? ' notice notice--warning' : ''}`}>{line}</p>
        </div>
        {!unlocked && !off && (
          <div className="clipbar__actions">
            <button type="button" className="btn btn--secondary" onClick={openShop}>
              {t('lock.button')}
            </button>
          </div>
        )}
        {unlocked && (
          <div className="clipbar__actions">
            {file && !busy ? (
              <>
                <button type="button" className="btn btn--primary" onClick={playing ? () => setPlaying('') : watch}>
                  {playing ? t('cb.hide') : t('cb.watch')}
                </button>
                {usedUp ? (
                  <button type="button" className="btn btn--secondary" onClick={openShop}>
                    {t('lock.button')}
                  </button>
                ) : (
                  <button type="button" className="btn btn--secondary" onClick={make}>
                    {t('cb.again')}
                  </button>
                )}
              </>
            ) : usedUp && !busy ? (
              <button type="button" className="btn btn--primary" onClick={openShop}>
                {t('lock.button')}
              </button>
            ) : (
              <button type="button" className="btn btn--primary" disabled={busy} onClick={make}>
                {t('an.clip.make')}
              </button>
            )}
          </div>
        )}
      </div>
      {busy && (
        <div className="clipbar__progress" aria-hidden="true">
          <span
            className={`clipbar__progress-fill${status?.state === 'filming' && (status.percent ?? 0) > 0 ? '' : ' clipbar__progress-fill--waiting'}`}
            style={status?.state === 'filming' && (status.percent ?? 0) > 0 ? { width: `${status.percent}%` } : undefined}
          />
        </div>
      )}
      {playing && (
        <video
          className="clipbar__video"
          src={playing}
          controls
          autoPlay
          ref={applyClipVolume}
          onVolumeChange={rememberClipVolume}
          onError={() => {
            setPlaying('');
            setError(t('clips.playFail'));
          }}
        />
      )}
    </div>
  );
}
