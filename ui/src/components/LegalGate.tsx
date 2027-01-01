import { useState } from 'react';
import type { ReactNode } from 'react';

import { Button } from './Button';
import { WindowControls } from './WindowControls';
import { BACKDROP_URL, SMALL_LOGO_URL } from '../assets';
import { bridge } from '../bridge/bridge';
import type { CommandResult } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { afterSaveFailed, canContinue, errorCode, fpsToSend } from './legalChoices';
import { dragRegion, windowControls } from '../window';
import './UpdateGate.css';
import './LegalGate.css';

/**
 * Accepting the terms (22 Dec 2026, include/csgo_project/legal_rules.hpp).
 *
 * Once for every player on the first start of the new launcher, right after
 * sign-in (a new player meets it at sign-up, the same moment for them), and
 * once more when a page really changes or the lowest age is raised. Never in
 * the middle of a match or a queue: it only shows before the launcher opens.
 *
 * Three boxes, none ticked beforehand: "I accept" the Terms and the EULA,
 * "I've read" the privacy page (only that it was read: it is not permission
 * and must not be called that later), and "I am 13 or older", with no date of
 * birth asked or kept. Continue works once all three are ticked. "I'm under
 * 13" gets a kind message and the way out. "Not now" tells them how to ask us
 * or have their data removed, and closes the app; it costs nothing.
 *
 * The FPS switch only shows once the launcher really collects FPS (the host
 * says so), and turning it off never stops anybody playing. While it is
 * hidden "not asked" is saved, never "sharing"; when collecting starts, those
 * players see only the FPS question once (fpsOnly).
 *
 * Review round 2 (23 Dec 2026): a failed save lets the player play (the host
 * asks again next start); pages that changed while they read are fetched again
 * and shown; the ways out really quit, even with "keep running in the tray" on.
 * The choices are in legalChoices.ts (tested by tools/legal_choices_check.mjs).
 *
 * THE WORDS ARE DRAFTS (marketing, Growth jobs 22 Dec 2026, file 13). They
 * live in tools/i18n_catalog.json under legal.* and nowhere else, so new
 * wording is one change there. The page addresses are LEGAL_PAGES below.
 */

/** The website's pages. One place: change an address here. */
export const LEGAL_PAGES = {
  terms: 'https://www.example.com/terms.html',
  eula: 'https://www.example.com/eula.html',
  privacy: 'https://www.example.com/privacy.html',
} as const;

export type LegalState = CommandResult<'auth/legal-state'>;

type Step = 'ask' | 'declined' | 'under';

/** Puts real links in place of {name} marks in a translated sentence. */
export function withLinks(sentence: string, links: Record<string, ReactNode>): ReactNode[] {
  return sentence.split(/(\{[a-z]+\})/).map((part, index) => {
    const name = /^\{([a-z]+)\}$/.exec(part)?.[1];
    return name && links[name] ? <span key={index}>{links[name]}</span> : <span key={index}>{part}</span>;
  });
}

// The window with the terms and the privacy page, shown until they are accepted.
export function LegalGate({ state: firstState, onDone }: { state: LegalState; onDone: () => void }) {
  const t = useT();
  const [state, setState] = useState<LegalState>(firstState);
  const [changedWhileReading, setChangedWhileReading] = useState(false);
  const [acceptTerms, setAcceptTerms] = useState(false);
  const [readPrivacy, setReadPrivacy] = useState(false);
  const [oldEnough, setOldEnough] = useState(false);
  const [fpsOn, setFpsOn] = useState(state.fpsOn);
  const [step, setStep] = useState<Step>('ask');
  const [busy, setBusy] = useState(false);
  const age = String(state.minAge);

  const open = (url: string) => {
    void bridge.invoke('shell/open-external', { url }).catch(() => undefined);
  };
  const link = (url: string, words: string) => (
    <button type="button" className="legal__link" onClick={() => open(url)}>
      {words}
    </button>
  );

  // Tells the host that the player accepted.
  const accept = () => {
    setBusy(true);
    bridge
      .invoke('auth/legal-accept', {
        steamId: state.steamId,
        terms: state.terms,
        eula: state.eula,
        privacy: state.privacy,
        minAge: state.minAge,
        acceptTerms,
        readPrivacy,
        oldEnough,
        fpsOnly: state.fpsOnly,
        fps: fpsToSend(state.fps, fpsOn),
      })
      .then(onDone)
      .catch((reason: unknown) => {
        if (afterSaveFailed(errorCode(reason)) === 'letIn') {
          onDone();
          return;
        }
        // The pages changed while they read: show the new ones. The ticks are
        // for the old pages, so they are cleared. If the new versions cannot
        // be read, the player carries on and is asked next start.
        bridge
          .invoke('auth/legal-state')
          .then((fresh) => {
            if (!fresh.needed || fresh.steamId !== state.steamId) {
              onDone();
              return;
            }
            setState(fresh);
            setAcceptTerms(false);
            setReadPrivacy(false);
            setOldEnough(false);
            setChangedWhileReading(true);
            setBusy(false);
          })
          .catch(() => onDone());
      });
  };

  const frame = (body: ReactNode) => (
    <div className="gate" {...dragRegion()}>
      <img className="gate__backdrop" src={BACKDROP_URL} alt="" aria-hidden="true" draggable={false} />
      <div className="gate__caption">
        <WindowControls />
      </div>
      <div className="gate__panel legal">{body}</div>
    </div>
  );

  if (step === 'under') {
    return frame(
      <>
        <img className="gate__mark" src={SMALL_LOGO_URL} alt="" aria-hidden="true" draggable={false} />
        <p className="gate__detail">{t('legal.underBody').split('{age}').join(age)}</p>
        <Button className="gate__action" onClick={() => windowControls.quit()}>
          {t('legal.close')}
        </Button>
        <button type="button" className="gate__secondary" onClick={() => setStep('ask')}>
          {t('legal.back')}
        </button>
      </>,
    );
  }

  if (step === 'declined') {
    return frame(
      <>
        <img className="gate__mark" src={SMALL_LOGO_URL} alt="" aria-hidden="true" draggable={false} />
        <p className="gate__detail">{t('legal.declined')}</p>
        <Button className="gate__action" onClick={() => windowControls.quit()}>
          {t('legal.close')}
        </Button>
        <button type="button" className="gate__secondary" onClick={() => setStep('ask')}>
          {t('legal.back')}
        </button>
      </>,
    );
  }

  if (state.fpsOnly) {
    return frame(
      <>
        <p className="gate__title">{t('legal.fpsOnly.title')}</p>
        <p className="gate__detail">{t('legal.fpsOnly.intro')}</p>
        <label className="legal__fps">
          <input type="checkbox" role="switch" checked={fpsOn} onChange={(event) => setFpsOn(event.target.checked)} />
          <span>
            <strong>{t('legal.fps.title')}</strong>
            <span className="legal__fps-body">{t('legal.fps.body')}</span>
          </span>
        </label>
        <p className="legal__small">
          {withLinks(t('legal.fpsOnly.privacy'), { privacy: link(LEGAL_PAGES.privacy, t('legal.link.privacy')) })}
        </p>
        <Button variant="primary" className="gate__action" disabled={busy} onClick={accept}>
          {busy ? t('legal.saving') : t('legal.continue')}
        </Button>
      </>,
    );
  }

  const allTicked = canContinue(false, { acceptTerms, readPrivacy, oldEnough });
  return frame(
    <>
      <p className="gate__title">{state.changed ? t('legal.changed.title') : t('legal.title')}</p>
      <p className="gate__detail">{state.changed ? t('legal.changed.intro') : t('legal.intro')}</p>
      {changedWhileReading && <p className="notice notice--warning">{t('legal.err.changed')}</p>}
      {state.changed && state.changeNote && <p className="notice legal__note">{state.changeNote}</p>}

      <div className="legal__boxes">
        <label className="legal__box">
          <input type="checkbox" checked={acceptTerms} onChange={(event) => setAcceptTerms(event.target.checked)} />
          <span>
            {withLinks(t('legal.accept.terms'), {
              terms: link(LEGAL_PAGES.terms, t('legal.link.terms')),
              eula: link(LEGAL_PAGES.eula, t('legal.link.eula')),
            })}
          </span>
        </label>
        <label className="legal__box">
          <input type="checkbox" checked={readPrivacy} onChange={(event) => setReadPrivacy(event.target.checked)} />
          <span>{withLinks(t('legal.read.privacy'), { privacy: link(LEGAL_PAGES.privacy, t('legal.link.privacy')) })}</span>
        </label>
        <label className="legal__box">
          <input type="checkbox" checked={oldEnough} onChange={(event) => setOldEnough(event.target.checked)} />
          <span>{t('legal.age').split('{age}').join(age)}</span>
        </label>
      </div>

      <div className="legal__points">
        <p className="overline">{t('legal.points.title')}</p>
        <ul>
          <li>{t('legal.point.recorded')}</li>
          <li>{t('legal.point.keep')}</li>
          <li>{t('legal.point.sell')}</li>
        </ul>
      </div>

      {state.fps && (
        <label className="legal__fps">
          <input type="checkbox" role="switch" checked={fpsOn} onChange={(event) => setFpsOn(event.target.checked)} />
          <span>
            <strong>{t('legal.fps.title')}</strong>
            <span className="legal__fps-body">{t('legal.fps.body')}</span>
          </span>
        </label>
      )}

      <p className="legal__small">{t('legal.english')}</p>

      <Button variant="primary" className="gate__action" disabled={!allTicked || busy} onClick={accept}>
        {busy ? t('legal.saving') : t('legal.continue')}
      </Button>
      <div className="legal__ways-out">
        <button type="button" className="gate__secondary" onClick={() => setStep('under')}>
          {t('legal.under').split('{age}').join(age)}
        </button>
        <button type="button" className="gate__secondary" onClick={() => setStep('declined')}>
          {t('legal.notNow')}
        </button>
      </div>
    </>,
  );
}
