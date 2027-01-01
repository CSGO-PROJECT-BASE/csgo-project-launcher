import { useCallback, useEffect, useRef, useState } from 'react';

import { ClipShare } from '../components/ClipShare';
import { ConfirmButton } from '../components/ConfirmButton';
import { Panel } from '../components/Panel';
import { bridge } from '../bridge/bridge';
import type { BridgeStatus, ClipFile } from '../bridge/types';
import { mapThumbnailUrl } from '../assets';
import { applyClipVolume, rememberClipVolume } from '../clipVolume';
import { useCount, useT } from '../i18n/i18n';
import { Button } from '../components/Button';
import type { PageId } from '../components/Sidebar';
import './Clips.css';

/**
 * The Clips page (7 Oct 2026): every highlight clip made on this PC, played
 * inside the launcher.
 *
 * The videos are the files in the game's csgo\cs_clips folder. The launcher
 * lists them (clips/list) and gives the folder a web address of its own
 * (clips/player) so a plain video element can play them. Each clip can also
 * be opened in the player's usual video player, shown in its folder, or
 * deleted.
 *
 * Clips are MADE from a match's page (the bar above its scoreboard); this
 * page is where they are kept.
 */

function when(seconds: number): string {
  if (!seconds) return '';
  return new Date(seconds * 1000).toLocaleString(undefined, {
    day: 'numeric', month: 'short', year: 'numeric', hour: '2-digit', minute: '2-digit',
  });
}

function size(bytes: number): string {
  return bytes >= 1024 * 1024 ? `${(bytes / (1024 * 1024)).toFixed(1)} MB` : `${Math.max(1, Math.round(bytes / 1024))} KB`;
}

/** "de_mirage" -> the small map picture the match lists use, or '' when there is none. */
function thumbnail(map: string): string {
  const name = map.replace(/^[a-z]{2}_/, '');
  return name ? mapThumbnailUrl(`${name}.jpg`) : '';
}

// The Clips page.
export function Clips({ status, onNavigate }: { status: BridgeStatus; onNavigate?: (page: PageId) => void }) {
  const t = useT();
  const count = useCount();
  const [clips, setClips] = useState<ClipFile[] | null>(null);
  const [base, setBase] = useState('');
  const [picked, setPicked] = useState<string | null>(null);
  const [off, setOff] = useState(false);
  const [notice, setNotice] = useState<string | null>(null);
  // Changes each time a clip is picked, so a clip made again under the same
  // name is fetched fresh instead of shown from the browser's memory.
  const [stamp, setStamp] = useState(0);

  // Old clips are renamed behind the page; while that goes on the list is
  // asked for again every two seconds, for two minutes at most.
  const again = useRef(0);
  // The player sits above the list now, so picking a clip further down
  // brings the player back into view (8 Oct 2026).
  const stage = useRef<HTMLDivElement>(null);
  const tries = useRef(0);
  // 7 Oct 2026: set when the page is left. Stopping the timer was not enough:
  // an answer that arrived after the player had gone elsewhere started the
  // timer again, so the list went on being asked for every two seconds (for
  // up to two minutes) with nobody looking at it.
  const gone = useRef(false);
  useEffect(() => {
    gone.current = false;
    return () => {
      gone.current = true;
      window.clearTimeout(again.current);
    };
  }, []);

  // Reads the list of clips.
  const load = useCallback(() => {
    bridge
      .invoke('clips/list')
      .then((answer) => {
        if (gone.current) return;
        window.clearTimeout(again.current);
        if (answer.tidying && tries.current < 60) {
          tries.current += 1;
          again.current = window.setTimeout(() => load(), 2000);
        }
        setClips(answer.clips);
        setPicked((current) =>
          current && answer.clips.some((clip) => clip.file === current) ? current : answer.clips[0]?.file ?? null,
        );
      })
      .catch((reason: unknown) => {
        setClips([]);
        setNotice(reason instanceof Error ? reason.message : String(reason));
      });
    bridge
      .invoke('clips/player')
      .then((answer) => setBase(answer.base))
      .catch(() => setBase(''));
  }, []);

  useEffect(() => {
    if (status !== 'ready') return;
    load();
    bridge
      .invoke('profile/perks')
      .then((perks) => setOff(perks.clips === 'off'))
      .catch(() => undefined);
  }, [status, load]);

  const open = (file: string, show: boolean) => {
    setNotice(null);
    bridge.invoke('clips/open-file', { file, show }).catch((reason: unknown) => {
      setNotice(reason instanceof Error ? reason.message : String(reason));
    });
  };
  const remove = (file: string) => {
    setNotice(null);
    // The video element lets go of the file first, or Windows will not delete it.
    setPicked(null);
    window.setTimeout(() => {
      bridge
        .invoke('clips/delete', { file })
        .catch((reason: unknown) => {
          setNotice(reason instanceof Error ? reason.message : String(reason));
        })
        .finally(load);
    }, 150);
  };

  const current = clips?.find((clip) => clip.file === picked) ?? null;

  return (
    <Panel
      title={t('clips.title')}
      subtitle={t('clips.sub')}
      actions={
        clips && clips.length > 0 ? (
          <span className="row__meta">{count('clips.count', clips.length).replace('{n}', String(clips.length))}</span>
        ) : undefined
      }
    >
      {off && <p className="row__meta">{t('clips.off')}</p>}
      {notice && <p className="notice notice--warning">{notice}</p>}
      {clips === null ? (
        <p className="row__meta">{t('clips.loading')}</p>
      ) : clips.length === 0 ? (
        <div className="empty-state">
          <p className="empty-state__detail">{t('clips.empty')}</p>
          {onNavigate && (
            <div className="empty-state__actions">
              <Button onClick={() => onNavigate('stats')}>{t('empty.toStats')}</Button>
            </div>
          )}
        </div>
      ) : (
        <div className="clips">
          <div className="clips__stage" ref={stage}>
            {current && base ? (
              <video
                key={`${current.file}:${stamp}`}
                className="clips__video"
                src={`${base}${encodeURIComponent(current.file)}?v=${current.madeAt}-${stamp}`}
                controls
                autoPlay={stamp > 0}
                ref={applyClipVolume}
                onVolumeChange={rememberClipVolume}
                onError={() => setNotice(t('clips.playFail'))}
              />
            ) : (
              <div className="clips__video clips__video--empty">
                <p className="row__meta">{current ? t('clips.playFail') : t('clips.pick')}</p>
              </div>
            )}
            {current && (
              <div className="clips__now">
                <div className="clips__now-text">
                  <p className="clips__now-title">{current.title}</p>
                  <p className="row__meta">
                    {[
                      current.round > 0 ? t('an.rounds.round').replace('{n}', String(current.round)) : '',
                      when(current.playedAt || current.madeAt),
                      size(current.bytes),
                    ]
                      .filter(Boolean)
                      .join(' · ')}
                  </p>
                </div>
                <div className="clips__now-actions">
                  <button type="button" className="btn btn--secondary" onClick={() => open(current.file, false)}>
                    {t('clips.openPlayer')}
                  </button>
                  <button type="button" className="btn btn--secondary" onClick={() => open(current.file, true)}>
                    {t('clips.showFolder')}
                  </button>
                  <ConfirmButton armedLabel={t('clips.deleteSure')} onConfirm={() => remove(current.file)}>
                    {t('clips.delete')}
                  </ConfirmButton>
                </div>
              </div>
            )}
            {/* 19 Nov 2026: upload it to YouTube or TikTok. */}
            {current && <ClipShare status={status} file={current.file} title={current.title} />}
          </div>
          <div className="clips__list" role="list">
            {clips.map((clip) => {
              const picture = thumbnail(clip.map);
              return (
                <button
                  key={clip.file}
                  type="button"
                  role="listitem"
                  className={`clips__item${clip.file === picked ? ' clips__item--on' : ''}`}
                  aria-current={clip.file === picked ? 'true' : undefined}
                  onClick={() => {
                    setNotice(null);
                    setPicked(clip.file);
                    setStamp((value) => value + 1);
                    stage.current?.scrollIntoView({ behavior: 'smooth', block: 'nearest' });
                  }}
                >
                  <span className="clips__thumb" aria-hidden="true">
                    {picture && <img src={picture} alt="" />}
                    <span className="clips__play" />
                  </span>
                  <span className="clips__item-text">
                    <span className="clips__item-title">{clip.title}</span>
                    <span className="row__meta">
                      {t('clips.made').replace('{when}', when(clip.madeAt))}
                    </span>
                  </span>
                </button>
              );
            })}
          </div>
        </div>
      )}
    </Panel>
  );
}
