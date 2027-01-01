import { useCallback, useEffect, useMemo, useState } from 'react';

import { ConfirmButton } from '../components/ConfirmButton';
import { MatchClipBar } from '../components/MatchClipBar';
import { Panel } from '../components/Panel';
import { bridge } from '../bridge/bridge';
import { usePlayerSummary } from '../bridge/useBridge';
import type { BridgeStatus, DemoFile } from '../bridge/types';
import { mapThumbnailUrl } from '../assets';
import { useCount, useT } from '../i18n/i18n';
import { Button } from '../components/Button';
import type { PageId } from '../components/Sidebar';
import './Demos.css';

/**
 * The Demos page (10 Nov 2026, Misc menu): every match recording on this PC,
 * with one button to watch it in the game and one to make a clip from it.
 *
 * The recordings are the game's own .dem files: the ones it saves of every
 * match in csgo\cs_recordings, and any put loose in the csgo folder (a game
 * server's recording someone sent, say). The launcher reads only each file's
 * header for the list (demos/list).
 *
 * Watch (demos/watch) opens the recording in the game straight away: the open
 * game is told to play it, or the game is started straight into it. A
 * recording that would trip the game up (a screen size change saved in it,
 * an empty table list, the team menu) is played from a cleaned copy, the same
 * way a clip is filmed. Refused while a match needs the player.
 *
 * The clip bar is the match page's own (MatchClipBar) given the recording:
 * the player is looked for in it by Steam account first and then by their
 * username, so a recording somebody else made still finds them.
 */

type Tab = 'all' | 'mine' | 'other';

function when(seconds: number): string {
  if (!seconds) return '';
  return new Date(seconds * 1000).toLocaleString(undefined, {
    weekday: 'short', day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit',
  });
}

/** The list's shorter form: "10 Nov, 20:15". */
function shortWhen(seconds: number): string {
  if (!seconds) return '';
  return new Date(seconds * 1000).toLocaleString(undefined, {
    day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit',
  });
}

function size(bytes: number): string {
  if (bytes >= 1024 * 1024 * 1024) return `${(bytes / (1024 * 1024 * 1024)).toFixed(1)} GB`;
  return bytes >= 1024 * 1024 ? `${Math.round(bytes / (1024 * 1024))} MB` : `${Math.max(1, Math.round(bytes / 1024))} KB`;
}

/** "de_mirage" -> the map picture the match lists use, or '' when there is none. */
function picture(map: string): string {
  const name = map.split('/').pop()?.replace(/^[a-z]{2}_/, '') ?? '';
  return name ? mapThumbnailUrl(`${name}.jpg`) : '';
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

// The Demos page.
export function Demos({ status, onNavigate }: { status: BridgeStatus; onNavigate?: (page: PageId) => void }) {
  const t = useT();
  const count = useCount();
  const { player } = usePlayerSummary(status);
  const [demos, setDemos] = useState<DemoFile[] | null>(null);
  const [gameSet, setGameSet] = useState(true);
  const [picked, setPicked] = useState<string | null>(null);
  const [tab, setTab] = useState<Tab>('all');
  const [query, setQuery] = useState('');
  const [error, setError] = useState<string | null>(null);
  const [done, setDone] = useState<string | null>(null);
  const [opening, setOpening] = useState(false);

  const load = useCallback(() => {
    bridge
      .invoke('demos/list')
      .then((answer) => {
        setDemos(answer.demos);
        setGameSet(answer.gameSet);
        setPicked((current) =>
          current && answer.demos.some((demo) => demo.file === current)
            ? current
            : (answer.demos.find((demo) => !demo.writing) ?? answer.demos[0])?.file ?? null,
        );
      })
      .catch((reason: unknown) => {
        setDemos([]);
        setError(errorText(reason));
      });
  }, []);

  useEffect(() => {
    if (status === 'ready') load();
  }, [status, load]);

  const shown = useMemo(() => {
    const words = query.trim().toLowerCase();
    return (demos ?? []).filter((demo) => {
      if (tab === 'mine' && !demo.own) return false;
      if (tab === 'other' && demo.own) return false;
      if (!words) return true;
      return [demo.title, demo.map, demo.player, demo.file].some((part) => part.toLowerCase().includes(words));
    });
  }, [demos, tab, query]);

  const current = demos?.find((demo) => demo.file === picked) ?? null;

  const pick = (file: string) => {
    setPicked(file);
    setError(null);
    setDone(null);
  };

  const watch = (demo: DemoFile) => {
    setError(null);
    setDone(null);
    setOpening(true);
    bridge
      .invoke('demos/watch', { demo: demo.file })
      .then((answer) => setDone(answer.note ? `${answer.message} ${answer.note}` : answer.message))
      .catch((reason: unknown) => setError(errorText(reason)))
      .finally(() => setOpening(false));
  };

  const show = (demo: DemoFile) => {
    setError(null);
    bridge.invoke('demos/show', { demo: demo.file }).catch((reason: unknown) => setError(errorText(reason)));
  };

  const remove = (demo: DemoFile) => {
    setError(null);
    setDone(null);
    bridge
      .invoke('demos/delete', { demo: demo.file })
      .then(() => setPicked(null))
      .catch((reason: unknown) => setError(errorText(reason)))
      .finally(load);
  };

  const tags = (demo: DemoFile): string[] => [
    demo.writing ? t('dm.tag.writing') : '',
    !demo.writing && demo.seconds <= 0 ? t('dm.tag.unfinished') : '',
    demo.own ? t('dm.tag.mine') : demo.gotv ? t('dm.tag.gotv') : '',
  ].filter(Boolean);

  const minutes = (demo: DemoFile): string =>
    demo.seconds > 0 ? t('dm.minutes').replace('{n}', String(Math.max(1, Math.round(demo.seconds / 60)))) : '';
  const facts = (demo: DemoFile): string =>
    [when(demo.playedAt), minutes(demo), size(demo.bytes)].filter(Boolean).join(' · ');
  // The list rows are narrow: the date and length only.
  const rowFacts = (demo: DemoFile): string => [shortWhen(demo.playedAt), minutes(demo)].filter(Boolean).join(' · ');

  return (
    <Panel
      title={t('dm.title')}
      subtitle={t('dm.sub')}
      actions={
        demos && demos.length > 0 ? (
          <span className="row__meta">{count('dm.count', demos.length).replace('{n}', String(demos.length))}</span>
        ) : undefined
      }
    >
      {!gameSet && <p className="notice notice--warning">{t('dm.noGame')}</p>}
      {demos === null ? (
        <p className="row__meta">{t('dm.loading')}</p>
      ) : demos.length === 0 ? (
        <>
          {error && <p className="notice notice--warning">{error}</p>}
          {gameSet && (
            <div className="empty-state">
              <p className="empty-state__detail">{t('dm.empty')}</p>
              {onNavigate && (
                <div className="empty-state__actions">
                  <Button onClick={() => onNavigate('play')}>{t('empty.toPlay')}</Button>
                </div>
              )}
            </div>
          )}
        </>
      ) : (
        <div className="demos">
          {current ? (
            <section className="demos__stage" aria-live="polite">
              <div className="demos__hero">
                {picture(current.map) && <img className="demos__hero-art" src={picture(current.map)} alt="" />}
                <div className="demos__hero-shade" />
                <div className="demos__hero-text">
                  <p className="overline demos__hero-over">
                    {tags(current).map((tag) => (
                      <span key={tag} className="demos__tag">
                        {tag}
                      </span>
                    ))}
                  </p>
                  <h3 className="demos__hero-title">{current.title || current.map || current.file}</h3>
                  <p className="demos__hero-facts">{facts(current)}</p>
                  {!current.own && current.player && !current.gotv && (
                    <p className="demos__hero-facts">{t('dm.by').replace('{name}', current.player)}</p>
                  )}
                </div>
              </div>

              <div className="demos__actions">
                <button
                  type="button"
                  className="btn btn--primary"
                  disabled={opening || current.writing}
                  onClick={() => watch(current)}
                >
                  {opening ? t('dm.opening') : t('dm.watch')}
                </button>
                <button type="button" className="btn btn--secondary" onClick={() => show(current)}>
                  {t('dm.showFolder')}
                </button>
                <ConfirmButton armedLabel={t('dm.deleteSure')} disabled={current.writing} onConfirm={() => remove(current)}>
                  {t('dm.delete')}
                </ConfirmButton>
              </div>
              {current.writing ? (
                <p className="notice notice--warning">{t('dm.writingNote')}</p>
              ) : (
                <p className="row__meta row__meta--wrap demos__hint">{t('dm.watchHint')}</p>
              )}
              {done && <p className="notice notice--positive">{done}</p>}
              {error && <p className="notice notice--warning">{error}</p>}

              {!current.writing && (
                <MatchClipBar
                  key={current.file}
                  demo={current.file}
                  map={current.map}
                  endedAt={current.endedAt}
                  name={player?.personaName ?? ''}
                  intro={t('dm.clipIntro')}
                />
              )}
            </section>
          ) : (
            <p className="row__meta">{t('dm.pick')}</p>
          )}

          <div className="demos__bar">
            <nav className="tabs" aria-label={t('dm.title')}>
              {(['all', 'mine', 'other'] as const).map((id) => (
                <button
                  key={id}
                  type="button"
                  className={`tab${tab === id ? ' tab--current' : ''}`}
                  aria-current={tab === id ? 'page' : undefined}
                  onClick={() => setTab(id)}
                >
                  {t(id === 'all' ? 'dm.tab.all' : id === 'mine' ? 'dm.tab.mine' : 'dm.tab.other')}
                </button>
              ))}
            </nav>
            <input
              className="field demos__search"
              value={query}
              placeholder={t('dm.search')}
              aria-label={t('dm.search')}
              onChange={(event) => setQuery(event.target.value)}
            />
          </div>

          {shown.length === 0 ? (
            <p className="row__meta">{t('dm.noMatch')}</p>
          ) : (
            <div className="demos__list" role="list">
              {shown.map((demo) => {
                const art = picture(demo.map);
                const on = demo.file === picked;
                return (
                  <button
                    key={demo.file}
                    type="button"
                    role="listitem"
                    className={`demos__item${on ? ' demos__item--on' : ''}`}
                    aria-current={on ? 'true' : undefined}
                    onClick={() => pick(demo.file)}
                  >
                    <span className="demos__thumb" aria-hidden="true">
                      {art && <img src={art} alt="" loading="lazy" />}
                      {demo.writing && <span className="demos__live" />}
                    </span>
                    <span className="demos__item-text">
                      <span className="demos__item-title">
                        {demo.title || demo.map || demo.file}
                        {/* 10 Nov 2026: a server's own recording says "Server recording"
                            in the player's language. The launcher never shows the word GOTV. */}
                        {!demo.own && (
                          <span className="demos__item-tag">{demo.gotv ? t('dm.tag.gotv') : '.dem'}</span>
                        )}
                      </span>
                      <span className="row__meta">{rowFacts(demo)}</span>
                    </span>
                  </button>
                );
              })}
            </div>
          )}
        </div>
      )}
    </Panel>
  );
}
