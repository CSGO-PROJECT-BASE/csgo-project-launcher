import { useEffect, useState } from 'react';

import { bridge } from '../bridge/bridge';
import type { PageId } from './Sidebar';
import { openUrl } from '../membership';
import { SOCIAL_SITES, socialShown, socialUrl } from '../socials';
import type { Socials } from '../socials';
import { useT } from '../i18n/i18n';
import '../pages/Socials.css';

/**
 * A player's linked social media accounts on their profile (19 Nov 2026).
 * Each opens the real site in the player's own browser. Shows nothing for a
 * player who has linked none, except on your own profile, where it offers
 * the Socials page.
 */
export function ProfileSocials({
  steamId,
  isOwn,
  onNavigate,
}: {
  steamId: string;
  isOwn: boolean;
  onNavigate?: (page: PageId) => void;
}) {
  const t = useT();
  const [socials, setSocials] = useState<Socials | null>(null);
  /** Creators only: how many players used their code. The host sends the number and nothing else. */
  const [broughtIn, setBroughtIn] = useState(-1);
  useEffect(() => {
    let current = true;
    setSocials(null);
    setBroughtIn(-1);
    bridge
      .invoke('socials/get', isOwn ? {} : { steamId })
      .then((answer) => {
        if (!current) return;
        setSocials(answer.socials);
        setBroughtIn(answer.broughtIn ?? -1);
      })
      .catch(() => {
        if (current) setSocials({});
      });
    return () => {
      current = false;
    };
  }, [steamId, isOwn]);

  if (socials === null) return null;
  const linked = SOCIAL_SITES.filter((site) => socials[site.id]);
  const brought = broughtIn >= 1 ? (
    <span className="profile-socials__chip profile-socials__chip--stat">
      <span className="profile-socials__site">{t('prf.broughtIn')}</span>
      <span>{broughtIn.toLocaleString()}</span>
    </span>
  ) : null;
  if (linked.length === 0) {
    if (!isOwn || !onNavigate) return brought ? <div className="profile-socials">{brought}</div> : null;
    return (
      <div className="profile-socials">
        {brought}
        <button type="button" className="profile-socials__chip" onClick={() => onNavigate('socials')}>
          {t('soc.profile.add')}
        </button>
      </div>
    );
  }
  return (
    <div className="profile-socials">
      {brought}
      {linked.map((site) => {
        const name = socials[site.id] ?? '';
        return (
          <button key={site.id} type="button" className="profile-socials__chip" onClick={() => openUrl(socialUrl(site.id, name))}>
            <span className="profile-socials__site">{site.label}</span>
            <span>{socialShown(site.id, name)}</span>
          </button>
        );
      })}
    </div>
  );
}
