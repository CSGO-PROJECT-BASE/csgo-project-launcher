import { useCallback, useEffect, useRef, useState } from 'react';

import { Button } from './Button';
import { WindowControls } from './WindowControls';
import { BACKDROP_URL, SMALL_LOGO_URL } from '../assets';
import { bridge } from '../bridge/bridge';
import { dragRegion } from '../window';
import { useT } from '../i18n/i18n';
import type { BridgeStatus, UpdateCheck } from '../bridge/types';
import './UpdateGate.css';

/**
 * The screen in front of sign-in.
 *
 * A launcher whose files do not match the community's release speaks a
 * different bridge contract, may hold a stale item catalog, and produces
 * failures that look like server faults to the player and to whoever reads the
 * support thread afterwards. So this runs first, and a mismatch is a STOP: the
 * sign-in screen is not rendered at all until the check passes.
 *
 * That is enforced by App.tsx returning this instead of <SignIn>, rather than
 * by an overlay drawn on top of it. An overlay is a thing a determined player
 * finds a way past; not rendering the screen is not.
 *
 * FOUR STATES, and the difference between the last two is the whole point:
 *
 *   checking      a loader, and nothing to do but wait
 *   up to date    this component unmounts and sign-in appears
 *   out of date   a stop, with one button: Update now, which hands over to
 *                 the installer's copy in the game folder (update/run) and
 *                 closes the launcher. Installs without that copy are told
 *                 to run the installer themselves.
 *   check failed  a stop, with a RETRY -- offline is not the same as corrupt,
 *                 and telling somebody with a flaky connection to reinstall is
 *                 how a working install gets destroyed
 *
 * There is deliberately no "continue anyway" -- in player builds. The whole
 * reason the gate exists is that the failures it prevents are ones nobody can
 * diagnose from the symptoms.
 *
 * ADMIN builds get one, because the gate is unpassable there by construction:
 * it compares this install against the release the INSTALLER produced, and a
 * launcher built from source has no `.cs_manifest.json` at all. Without this
 * the people who work on the launcher cannot open the launcher. The escape is
 * gated on `enforced`, which the native side compiles as a literal `true` in
 * player builds -- so it is absent from their bundle rather than hidden in it.
 */

/**
 * The automatic check, at most one at a time across every mount of this gate.
 *
 * A player's log showed ELEVEN update/check calls in seven seconds -- one at
 * startup and then a burst as the gate was mounted and remounted behind an
 * auth state that had not settled. Each one is a fresh HTTPS request with a
 * twenty-second timeout against a ~2MB manifest, so on the day the update
 * server was refusing connections every launcher in the community was opening
 * a fistful of doomed requests at it. That is the shape of a self-inflicted
 * outage: the moment the server is in trouble, the clients try eleven times
 * harder.
 *
 * The guard lives at module scope rather than in a ref because a remount is
 * exactly the case a ref cannot see. Cleared when the request settles, so the
 * NEXT mount checks again -- this collapses a storm, it does not cache an
 * answer.
 */
let inFlightCheck: Promise<UpdateCheck> | null = null;

/** The newest installer, the same file as the website's Download button. */
const INSTALLER_DOWNLOAD_URL = 'https://example.com/assets/downloads/CsgoProjectInstaller.exe';

function runUpdateCheck(force: boolean): Promise<UpdateCheck> {
  // Retry is the player pressing a button and expecting something to happen,
  // so it always starts its own request. Only the automatic path shares.
  if (!force && inFlightCheck) {
    return inFlightCheck;
  }
  const request = bridge.invoke('update/check').finally(() => {
    if (inFlightCheck === request) {
      inFlightCheck = null;
    }
  });
  inFlightCheck = request;
  return request;
}

interface UpdateGateProps {
  status: BridgeStatus;
  /** Called once, when the check passes. */
  onPass: () => void;
}

export function UpdateGate({ status, onPass }: UpdateGateProps) {
  const t = useT();
  const [check, setCheck] = useState<UpdateCheck | null>(null);
  const [checking, setChecking] = useState(true);
  // "Update now": idle, starting (waiting for the Windows prompt), or failed.
  // On success the launcher closes, so there is no "started" state to show.
  const [runState, setRunState] = useState<'idle' | 'starting' | 'failed'>('idle');

  // Nothing is set on a gate that has already gone away: a remount storm means
  // several of these can be in flight, and the last one to finish must not
  // write over a newer mount's answer.
  const alive = useRef(true);
  useEffect(() => {
    alive.current = true;
    return () => {
      alive.current = false;
    };
  }, []);

  // 7 Oct 2026: the words are read through this, so the check below does not
  // depend on them. When the player's language finished loading the check was
  // rebuilt and run a second time, fetching the whole file list again.
  const tRef = useRef(t);
  tRef.current = t;
  // Asks whether there is an update.
  const check_ = useCallback((force: boolean) => {
    setChecking(true);
    runUpdateCheck(force)
      .then((result) => {
        if (!alive.current) return;
        setCheck(result);
        if (result.status === 'up-to-date') onPass();
      })
      .catch((reason: unknown) => {
        if (!alive.current) return;
        // The command itself is meant never to fail, so a rejection here means
        // the launcher is too old to answer it at all. That is the strongest
        // possible evidence of being out of date -- but it is reported as a
        // failed CHECK, because the launcher cannot verify what it cannot ask.
        setCheck({
          status: 'check-failed',
          // A launcher too old to answer update/check is too old to be
          // trusted about whether the gate applies to it.
          enforced: true,
          localVersion: '',
          remoteVersion: '',
          changedCount: 0,
          removedCount: 0,
          changed: [],
          message:
            reason instanceof Error
              ? reason.message
              : tRef.current('update.cannotCheck'),
          installerAvailable: false,
        });
      })
      .finally(() => {
        if (alive.current) setChecking(false);
      });
  }, [onPass]);

  // The automatic check shares whatever is already in flight.
  const run = useCallback(() => check_(true), [check_]);

  // 19 Dec 2026: an old installer copy (see installerOutdated) is replaced by
  // downloading the newest installer once from the website.
  const getInstaller = useCallback(() => {
    void bridge.invoke('shell/open-external', { url: INSTALLER_DOWNLOAD_URL }).catch(() => undefined);
  }, []);

  const updateNow = useCallback(() => {
    setRunState('starting');
    bridge.invoke('update/run').catch(() => {
      if (alive.current) setRunState('failed');
    });
  }, []);

  useEffect(() => {
    if (status !== 'ready') return;
    check_(false);
  }, [status, check_]);

  const failed = check?.status === 'check-failed';
  const stale = check?.status === 'out-of-date';
  // Admin builds only. Rendered as a deliberately quiet, secondary control:
  // it is an escape hatch for whoever is developing the launcher, not an
  // option anybody should reach for to make a warning go away.
  const canOverride = check !== null && check.enforced === false;

  return (
    <div className="gate" {...dragRegion()}>
      <img
        className="gate__backdrop"
        src={BACKDROP_URL}
        alt=""
        aria-hidden="true"
        draggable={false}
      />

      {/* This screen replaces the whole shell, so it is the only title bar the
          window has while it is up. */}
      <div className="gate__caption">
        <WindowControls />
      </div>

      <div className="gate__panel" role="status" aria-live="polite">
        <img
          className="gate__mark"
          src={SMALL_LOGO_URL}
          alt=""
          aria-hidden="true"
          draggable={false}
        />

        {checking ? (
          <>
            {/* One SVG ring, one CSS rotation. No JS per frame, and it is the
                only thing moving on a screen whose job is to say "wait". */}
            <span className="gate__loader" aria-hidden="true">
              <svg viewBox="0 0 44 44">
                <circle className="gate__loader-track" cx="22" cy="22" r="19" />
                <circle className="gate__loader-arc" cx="22" cy="22" r="19" />
              </svg>
            </span>
            <p className="gate__title">{t('update.checking')}</p>
            <p className="gate__detail">{t('update.checking.detail')}</p>
          </>
        ) : (
          <>
            <p className={`gate__title${stale ? ' gate__title--stale' : ''}`}>
              {stale ? t('update.available') : t('update.failed')}
            </p>
            {/* The launcher's own words. It distinguishes offline from missing
                manifest from bad files, and rewording it here would flatten
                three different problems into one vague sentence. */}
            {/* Out of date: the title, the versions and the note under Update
                now say it all, in the player's language; the launcher's own
                English sentence would also tell them to close it and run the
                installer, which the button now does for them. */}
            {!stale && <p className="gate__detail">{check?.message}</p>}

            {stale && check && check.changedCount + check.removedCount > 0 && (
              <div className="gate__files">
                <p className="overline">
                  {t('update.filesToUpdate').replace('{n}', String(check.changedCount))}
                  {check.removedCount > 0 &&
                    ` \u00b7 ${t('update.filesToRemove').replace('{n}', String(check.removedCount))}`}
                </p>
                <ul className="gate__file-list">
                  {check.changed.map((path) => (
                    <li key={path}>{path}</li>
                  ))}
                  {check.changedCount > check.changed.length && (
                    <li className="gate__file-more">
                      {t('update.moreFiles').replace(
                        '{n}',
                        String(check.changedCount - check.changed.length),
                      )}
                    </li>
                  )}
                </ul>
              </div>
            )}

            {(check?.localVersion || check?.remoteVersion) && (
              <dl className="gate__versions">
                <div>
                  <dt className="overline">{t('update.installed')}</dt>
                  <dd>{check.localVersion || t('update.unknown')}</dd>
                </div>
                <div>
                  <dt className="overline">{t('update.current')}</dt>
                  <dd>{check.remoteVersion || t('update.unknown')}</dd>
                </div>
              </dl>
            )}

            {/* One click: the installer's copy in the game folder updates the
                changed files and opens the launcher again. Without that copy
                (an install made by the old installer) the player is told to
                run the installer, as before. */}
            {stale && check && check.installerAvailable && (
              <>
                <Button
                  variant="primary"
                  className="gate__action"
                  onClick={updateNow}
                  disabled={runState === 'starting'}
                >
                  {runState === 'starting' ? t('update.run.starting') : t('update.run')}
                </Button>
                <p className={`gate__run-note${runState === 'failed' ? ' gate__run-note--failed' : ''}`}>
                  {runState === 'failed' ? t('update.run.failed') : t('update.run.detail')}
                </p>
              </>
            )}
            {stale && check && check.installerOutdated && (
              <>
                <Button variant="primary" className="gate__action" onClick={getInstaller}>
                  {t('update.run.getInstaller')}
                </Button>
                <p className="gate__run-note">{t('update.run.oldInstaller')}</p>
              </>
            )}
            {stale && check && !check.installerAvailable && !check.installerOutdated && (
              <p className="gate__run-note">{t('update.run.manual')}</p>
            )}

            {/* Retry only where retrying could change the answer. Offering it
                on an out-of-date install would invite somebody to press it
                until it lets them through, and it never will. */}
            {failed && (
              <Button variant="primary" className="gate__action" onClick={run}>
                {t('common.retry')}
              </Button>
            )}

            {canOverride && (
              <>
                <Button className="gate__action" onClick={onPass}>
                  Continue anyway
                </Button>
                <p className="gate__override">
                  Admin build: the update gate does not apply to a launcher built from
                  source. Anyone signing in from here is running files the community is not.
                </p>
              </>
            )}
          </>
        )}
      </div>
    </div>
  );
}
