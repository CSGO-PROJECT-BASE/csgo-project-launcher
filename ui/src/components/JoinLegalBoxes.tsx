import type { ReactNode } from 'react';

import { LEGAL_PAGES, withLinks } from './LegalGate';
import { bridge } from '../bridge/bridge';
import { useT } from '../i18n/i18n';

/**
 * The two boxes about our pages on the sign-up form (30 Dec 2026, the owner:
 * "Just make them tick boxes with a hyperlink to it").
 *
 * Same sentences and links as the screen after signing in (LegalGate.tsx).
 * Never ticked beforehand and never kept: a form that comes back after a
 * restart is ticked again. They only open the Check me button; nothing is
 * sent or saved here. The record of who accepted which version stays the
 * screen after signing in, because only there is the version known.
 */
export interface JoinLegalTicks {
  acceptTerms: boolean;
  readPrivacy: boolean;
}

export const NO_LEGAL_TICKS: JoinLegalTicks = { acceptTerms: false, readPrivacy: false };

export function JoinLegalBoxes({
  ticks,
  onChange,
}: {
  ticks: JoinLegalTicks;
  onChange: (ticks: JoinLegalTicks) => void;
}) {
  const t = useT();
  const link = (url: string, words: string): ReactNode => (
    <button
      type="button"
      className="legal__link"
      onClick={() => void bridge.invoke('shell/open-external', { url }).catch(() => undefined)}
    >
      {words}
    </button>
  );
  return (
    <>
      <label className="join__check">
        <input
          type="checkbox"
          checked={ticks.acceptTerms}
          onChange={(event) => onChange({ ...ticks, acceptTerms: event.target.checked })}
        />
        <span>
          {withLinks(t('legal.accept.terms'), {
            terms: link(LEGAL_PAGES.terms, t('legal.link.terms')),
            eula: link(LEGAL_PAGES.eula, t('legal.link.eula')),
          })}
        </span>
      </label>
      <label className="join__check">
        <input
          type="checkbox"
          checked={ticks.readPrivacy}
          onChange={(event) => onChange({ ...ticks, readPrivacy: event.target.checked })}
        />
        <span>{withLinks(t('legal.read.privacy'), { privacy: link(LEGAL_PAGES.privacy, t('legal.link.privacy')) })}</span>
      </label>
    </>
  );
}
