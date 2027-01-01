import { NeedsDiscordNote } from '../components/NeedsDiscordNote';
import { useEffect, useState } from 'react';

import { Button } from '../components/Button';
import { Panel } from '../components/Panel';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus } from '../bridge/types';
import type { Perks } from '../analysis';
import { PATREON_URL, SHOP_URL, openUrl } from '../membership';
import { SOCIAL_SITES, socialNameFrom, socialUrl } from '../socials';
import type { SocialSite, Socials as SocialList } from '../socials';
import { useDiscord } from '../discord';
import { UPLOAD_SITE_LABEL, useUploadAccounts } from '../uploads';
import type { UploadSite } from '../uploads';
import { useT } from '../i18n/i18n';
import { SOCIAL_ICON_PATHS } from '../socialIcons';
import './Socials.css';

/**
 * The Socials page (19 Nov 2026, Misc menu).
 *
 *   Your accounts   YouTube, Twitch, TikTok, Kick, X, Instagram and Facebook.
 *                   Only the account name is kept (socials.ts), and they show
 *                   on the player's profile for everyone to find them.
 *   Discord         a row in the same list, connected the same way as in
 *                   Settings (19 Nov 2026: it was its own panel).
 *   Upload clips    connect YouTube and TikTok to upload clips from the Clips
 *                   page (video_upload.hpp).
 *   Membership      Supporter and Supporter+ are on Patreon: one button to
 *                   join there and one to link Patreon on the website's Shop
 *                   page, which is what switches a membership on.
 *   Posting reward  what the daily posting reward is and where it is claimed
 *                   (the claim-rewards channel in our Discord).
 */

const DISCORD_INVITE = 'https://discord.gg/your-invite';

const errorText = (reason: unknown) => (reason instanceof Error ? reason.message : String(reason));

// The page with your links to other websites.
export function Socials({ status }: { status: BridgeStatus }) {
  const t = useT();
  const [stored, setStored] = useState<SocialList | null>(null);
  const [draft, setDraft] = useState<Record<SocialSite, string>>(() => blank());
  const [saving, setSaving] = useState(false);
  const [message, setMessage] = useState<{ text: string; good: boolean } | null>(null);
  const [perks, setPerks] = useState<Perks | null>(null);
  const discord = useDiscord(status);
  const uploads = useUploadAccounts(status);

  useEffect(() => {
    let current = true;
    bridge
      .invoke('socials/get', {})
      .then((answer) => {
        if (!current) return;
        setStored(answer.socials);
        setDraft(fill(answer.socials));
      })
      .catch((reason: unknown) => {
        if (!current) return;
        setStored({});
        setMessage({ text: errorText(reason), good: false });
      });
    bridge
      .invoke('profile/perks')
      .then((answer) => {
        if (current) setPerks(answer);
      })
      .catch(() => undefined);
    return () => {
      current = false;
    };
  }, [status]);

  // What would be saved, and the first entry that cannot be a name.
  const cleaned: SocialList = {};
  let bad: string | null = null;
  for (const site of SOCIAL_SITES) {
    const name = socialNameFrom(site.id, draft[site.id]);
    if (name === null) {
      bad = bad ?? site.label;
    } else if (name !== '') {
      cleaned[site.id] = name;
    }
  }
  const changed = stored !== null && JSON.stringify(sorted(cleaned)) !== JSON.stringify(sorted(stored));

  const save = () => {
    if (bad) return;
    setSaving(true);
    setMessage(null);
    bridge
      .invoke('socials/set', { socials: cleaned })
      .then((answer) => {
        setStored(answer.socials);
        setDraft(fill(answer.socials));
        setMessage({ text: t('soc.saved'), good: true });
      })
      .catch((reason: unknown) => setMessage({ text: errorText(reason), good: false }))
      .finally(() => setSaving(false));
  };

  const tier = perks?.supporter ? (perks.role === 'supporter' ? 'Supporter+' : 'Supporter') : '';

  return (
    <div className="socials">
      <Panel title={t('soc.title')} subtitle={t('soc.sub')}>
        {stored === null ? (
          <p className="row__meta">{t('soc.loading')}</p>
        ) : (
          <>
            <div className="socials__list">
              <div className="socials__row">
                <span className="socials__site"><SiteIcon site="discord" />Discord</span>
                <span className="socials__status">
                  {discord.discord?.linked
                    ? discord.discord.discordUsername
                      ? t('sys.discord.connectedAs').replace('{name}', discord.discord.discordUsername)
                      : t('sys.discord.connectedNoName')
                    : discord.connecting
                      ? t('discord.browser')
                      : t('discord.notConnected')}
                </span>
                {discord.discord?.linked ? (
                  <Button className="socials__open" onClick={discord.unlink}>
                    {t('discord.disconnect')}
                  </Button>
                ) : (
                  <Button className="socials__open" variant="primary" disabled={discord.connecting} onClick={discord.connect}>
                    {discord.connecting ? t('discord.waiting') : t('discord.connect')}
                  </Button>
                )}
              </div>
              {SOCIAL_SITES.map((site, index) => {
                const typed = draft[site.id];
                const name = socialNameFrom(site.id, typed);
                const savedName = stored[site.id];
                return (
                  <label key={site.id} className="socials__row" style={{ animationDelay: `${(index + 1) * 40}ms` }}>
                    <span className={`socials__site socials__site--${site.id}`}>
                      <SiteIcon site={site.id} />
                      {site.label}
                    </span>
                    <input
                      className={`field socials__input${name === null ? ' socials__input--bad' : ''}`}
                      value={typed}
                      maxLength={200}
                      spellCheck={false}
                      placeholder={t('soc.placeholder').replace('{site}', site.label)}
                      onChange={(event) => {
                        const value = event.target.value;
                        setDraft((before) => ({ ...before, [site.id]: value }));
                        setMessage(null);
                      }}
                    />
                    {savedName ? (
                      <Button className="socials__open" onClick={() => openUrl(socialUrl(site.id, savedName))}>
                        {t('soc.open')}
                      </Button>
                    ) : (
                      <span className="socials__open socials__open--empty" aria-hidden="true" />
                    )}
                  </label>
                );
              })}
            </div>
            {discord.error && <p className="notice notice--warning">{discord.error}</p>}
            {bad && <p className="notice notice--warning">{t('soc.bad').replace('{site}', bad)}</p>}
            {message && <p className={`notice ${message.good ? 'notice--positive' : 'notice--warning'}`}>{message.text}</p>}
            <div className="socials__actions">
              <Button variant="primary" disabled={saving || !changed || bad !== null} onClick={save}>
                {saving ? t('soc.saving') : t('soc.save')}
              </Button>
            </div>
          </>
        )}
      </Panel>

      <Panel title={t('up.accounts.title')} subtitle={t('up.accounts.sub')}>
        {uploads.accounts === null ? (
          <p className="row__meta">{t('soc.loading')}</p>
        ) : (
          <div className="socials__list">
            {(['youtube', 'tiktok'] as UploadSite[]).map((site) => {
              const account = uploads.accounts?.[site];
              if (!account) return null;
              return (
                <div key={site} className="socials__row">
                  <span className="socials__site">
                    <SiteIcon site={site} />
                    {UPLOAD_SITE_LABEL[site]}
                  </span>
                  <span className="socials__status">
                    {!account.ready
                      ? t('up.notReady').replace('{site}', UPLOAD_SITE_LABEL[site])
                      : account.connected
                        ? account.name
                          ? t('up.connectedAs').replace('{name}', account.name)
                          : t('up.connected')
                        : account.state === 'waiting'
                          ? t('up.waiting')
                          : account.state === 'failed' && account.message
                            ? account.message
                            : t('discord.notConnected')}
                  </span>
                  {account.connected ? (
                    <Button className="socials__open" onClick={() => uploads.disconnect(site)}>
                      {t('discord.disconnect')}
                    </Button>
                  ) : (
                    <Button
                      className="socials__open"
                      variant="primary"
                      disabled={!account.ready || account.state === 'waiting'}
                      onClick={() => uploads.connect(site)}
                    >
                      {t('up.connect').replace('{site}', UPLOAD_SITE_LABEL[site])}
                    </Button>
                  )}
                </div>
              );
            })}
          </div>
        )}
        {uploads.error && <p className="notice notice--warning">{uploads.error}</p>}
      </Panel>

      <div className="socials__cards">
        <Panel title={t('soc.member.title')}>
          <p className="socials__text">{t('soc.member.text')}</p>
          <p className="row__meta">
            {tier ? t('soc.member.yours').replace('{tier}', tier) : perks ? t('soc.member.none') : ''}
          </p>
          <div className="socials__actions">
            <Button variant="primary" onClick={() => openUrl(PATREON_URL)}>
              {t('soc.member.join')}
            </Button>
            <Button onClick={() => openUrl(SHOP_URL)}>{t('soc.member.link')}</Button>
          </div>
        </Panel>

        <Panel title={t('soc.post.title')}>
          <p className="socials__text">{t('soc.post.text')}</p>
          <NeedsDiscordNote status={status} what="reward" />
          <div className="socials__actions">
            <Button onClick={() => openUrl(DISCORD_INVITE)}>{t('soc.post.open')}</Button>
          </div>
        </Panel>
      </div>
    </div>
  );
}

function blank(): Record<SocialSite, string> {
  return { youtube: '', twitch: '', tiktok: '', kick: '', x: '', instagram: '', facebook: '' };
}

function fill(socials: SocialList): Record<SocialSite, string> {
  const out = blank();
  for (const site of SOCIAL_SITES) {
    const name = socials[site.id];
    if (name) out[site.id] = name;
  }
  return out;
}

function sorted(socials: SocialList): Array<[string, string]> {
  return Object.entries(socials)
    .filter((entry): entry is [string, string] => typeof entry[1] === 'string' && entry[1] !== '')
    .sort(([a], [b]) => a.localeCompare(b));
}

/** A site's own logo beside its name (29 Nov 2026), in the text colour. */
function SiteIcon({ site }: { site: string }) {
  const path = SOCIAL_ICON_PATHS[site];
  if (!path) return null;
  return (
    <svg className="socials__icon" viewBox="0 0 24 24" width="18" height="18" aria-hidden="true" focusable="false">
      <path d={path} fill="currentColor" />
    </svg>
  );
}
