import { useEffect, useRef, useState } from 'react';

import { Button } from './Button';
import { bridge } from '../bridge/bridge';
import { openUrl } from '../membership';
import { UPLOAD_SITE_LABEL, useUploadAccounts } from '../uploads';
import type { UploadSite, UploadStatus } from '../uploads';
import type { MessageKey } from '../i18n/catalog';
import { useT } from '../i18n/i18n';
import './ClipShare.css';

/**
 * Share a clip to YouTube or TikTok (19 Nov 2026), under the player on the
 * Clips page. The clip goes straight from this PC to the site
 * (video_upload.hpp).
 *
 *   YouTube  title, description and who can see it, then Upload.
 *   TikTok   sent to the player's TikTok inbox as a draft. TikTok does not
 *            take a caption this way, so a ready caption is offered to copy.
 *
 * Both have the daily posting reward box, which puts #ad at the start, and
 * the site's own terms, which YouTube and TikTok ask apps to show.
 */

const YOUTUBE_TERMS = 'https://www.youtube.com/t/terms';
const GOOGLE_PRIVACY = 'https://policies.google.com/privacy';
const TIKTOK_TERMS = 'https://www.tiktok.com/legal/page/global/terms-of-service/en';

const errorText = (reason: unknown) => (reason instanceof Error ? reason.message : String(reason));

// The window for sending a clip to YouTube or TikTok.
export function ClipShare({ status, file, title }: { status: string; file: string; title: string }) {
  const t = useT();
  const { accounts, error, connect } = useUploadAccounts(status);
  const [site, setSite] = useState<UploadSite>('youtube');
  const [heading, setHeading] = useState('');
  const [description, setDescription] = useState('');
  const [privacy, setPrivacy] = useState<'public' | 'unlisted' | 'private'>('public');
  const [forReward, setForReward] = useState(false);
  const [upload, setUpload] = useState<UploadStatus | null>(null);
  const [problem, setProblem] = useState<string | null>(null);
  const [copied, setCopied] = useState(false);
  const timer = useRef(0);

  // A fresh title and description for each clip.
  useEffect(() => {
    setHeading(`${title} | CS:GO Project`);
    setDescription(t('up.defaultText'));
    setProblem(null);
    setCopied(false);
  }, [file, title, t]);

  const busy = upload?.state === 'uploading' || upload?.state === 'processing';

  // How the upload is going, every second and a half while it runs.
  const follow = () => {
    window.clearTimeout(timer.current);
    bridge
      .invoke('uploads/status')
      .then((answer) => {
        setUpload(answer);
        if (answer.state === 'uploading' || answer.state === 'processing') {
          timer.current = window.setTimeout(follow, 1500);
        }
      })
      .catch(() => undefined);
  };
  useEffect(() => {
    if (status === 'ready') follow();
    return () => window.clearTimeout(timer.current);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [status]);

  if (!accounts) return null;
  const account = accounts[site];
  const withAd = (text: string) => (forReward && !/^\s*#ad\b/i.test(text) ? `#ad ${text}` : text);
  const caption = withAd(`${title} ${t('up.captionTail')}`);

  const start = () => {
    setProblem(null);
    bridge
      .invoke('uploads/start', {
        provider: site,
        file,
        title: forReward ? withAd(heading).slice(0, 100) : heading,
        description: withAd(description),
        privacy,
      })
      .then(follow)
      .catch((reason: unknown) => setProblem(errorText(reason)));
  };

  const copyCaption = () => {
    void navigator.clipboard
      .writeText(caption)
      .then(() => setCopied(true))
      .catch(() => setCopied(false));
  };

  // The upload being shown is about this clip and this site.
  const shown = upload && upload.state !== 'idle' && upload.file === file && upload.provider === site ? upload : null;

  return (
    <section className="clipshare">
      <div className="clipshare__head">
        <p className="overline">{t('up.title')}</p>
        <div className="tabs clipshare__sites" role="tablist">
          {(['youtube', 'tiktok'] as UploadSite[]).map((one) => (
            <button
              key={one}
              type="button"
              role="tab"
              aria-selected={site === one}
              className={`tab${site === one ? ' tab--current' : ''}`}
              onClick={() => setSite(one)}
            >
              {UPLOAD_SITE_LABEL[one]}
            </button>
          ))}
        </div>
      </div>

      {!account.ready ? (
        <p className="row__meta">{accounts.note || t('up.notReady').replace('{site}', UPLOAD_SITE_LABEL[site])}</p>
      ) : !account.connected ? (
        <div className="clipshare__connect">
          <p className="row__meta">
            {account.state === 'waiting'
              ? t('up.waiting')
              : account.state === 'failed' && account.message
                ? account.message
                : t(site === 'youtube' ? 'up.connectYoutube' : 'up.connectTiktok')}
          </p>
          <Button variant="primary" disabled={account.state === 'waiting'} onClick={() => connect(site)}>
            {t('up.connect').replace('{site}', UPLOAD_SITE_LABEL[site])}
          </Button>
        </div>
      ) : (
        <div className="clipshare__form">
          {account.name && <p className="row__meta">{t('up.to').replace('{name}', account.name)}</p>}
          {site === 'youtube' ? (
            <>
              <label className="clipshare__field">
                <span className="overline">{t('up.videoTitle')}</span>
                <input className="field" value={heading} maxLength={100} onChange={(event) => setHeading(event.target.value)} />
              </label>
              <label className="clipshare__field">
                <span className="overline">{t('up.description')}</span>
                <textarea
                  className="field clipshare__text"
                  value={description}
                  maxLength={4900}
                  rows={4}
                  onChange={(event) => setDescription(event.target.value)}
                />
              </label>
              <div className="clipshare__field">
                <span className="overline">{t('up.who')}</span>
                <div className="tabs" role="radiogroup" aria-label={t('up.who')}>
                  {(['public', 'unlisted', 'private'] as const).map((one) => (
                    <button
                      key={one}
                      type="button"
                      role="radio"
                      aria-checked={privacy === one}
                      className={`tab${privacy === one ? ' tab--current' : ''}`}
                      onClick={() => setPrivacy(one)}
                    >
                      {t(`up.privacy.${one}` as MessageKey)}
                    </button>
                  ))}
                </div>
              </div>
            </>
          ) : (
            <>
              <p className="clipshare__note">{t('up.tiktokHow')}</p>
              <div className="clipshare__caption">
                <span className="clipshare__caption-text">{caption}</span>
                <Button onClick={copyCaption}>{copied ? t('up.copied') : t('up.copy')}</Button>
              </div>
            </>
          )}
          <label className="clipshare__reward">
            <input type="checkbox" checked={forReward} onChange={(event) => setForReward(event.target.checked)} />
            <span>{t('up.reward')}</span>
          </label>
          <div className="clipshare__actions">
            <Button variant="primary" disabled={busy || heading.trim() === ''} onClick={start}>
              {site === 'youtube' ? t('up.upload') : t('up.send')}
            </Button>
          </div>
          <p className="clipshare__legal">
            {site === 'youtube' ? (
              <>
                {t('up.legalYoutube')}{' '}
                <button type="button" className="clipshare__link" onClick={() => openUrl(YOUTUBE_TERMS)}>
                  {t('up.youtubeTerms')}
                </button>{' '}
                ·{' '}
                <button type="button" className="clipshare__link" onClick={() => openUrl(GOOGLE_PRIVACY)}>
                  {t('up.googlePrivacy')}
                </button>
              </>
            ) : (
              <>
                {t('up.legalTiktok')}{' '}
                <button type="button" className="clipshare__link" onClick={() => openUrl(TIKTOK_TERMS)}>
                  {t('up.tiktokTerms')}
                </button>
              </>
            )}
          </p>
        </div>
      )}

      {shown && (
        <div className={`clipshare__status clipshare__status--${shown.state}`}>
          {(shown.state === 'uploading' || shown.state === 'processing') && (
            <div className="clipshare__bar" aria-hidden="true">
              <span className="clipshare__bar-fill" style={{ width: `${Math.max(3, shown.percent)}%` }} />
            </div>
          )}
          <p className={shown.state === 'failed' ? 'notice notice--warning' : 'row__meta row__meta--wrap'}>
            {shown.state === 'uploading' ? `${shown.message} ${shown.percent}%` : shown.message}
          </p>
          {shown.state === 'done' && shown.url && (
            <Button onClick={() => openUrl(shown.url)}>{t('up.open').replace('{site}', UPLOAD_SITE_LABEL[site])}</Button>
          )}
        </div>
      )}
      {(problem || error) && <p className="notice notice--warning">{problem ?? error}</p>}
    </section>
  );
}
