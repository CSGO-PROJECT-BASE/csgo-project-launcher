import { Fragment, useCallback, useEffect, useRef, useState } from 'react';

import { Button } from '../components/Button';
import { DiscordPanel } from '../components/DiscordPanel';
import { FpsSharePanel } from '../components/FpsSharePanel';
import { SettingSwitch } from '../components/SettingSwitch';
import { LocalePanel } from '../components/LocalePanel';
import { Panel } from '../components/Panel';
import { bridge } from '../bridge/bridge';
import { menuSoundsEnabled, onMenuSoundsChange, playGameSound, setMenuSoundsEnabled } from '../gameSounds';
import { useT } from '../i18n/i18n';
import type { MessageKey } from '../i18n/catalog';
import { translateArgsNote } from '../launchErrors';
import type { BridgeStatus, LauncherSettings, SettingApplied } from '../bridge/types';
import './Settings.css';

/**
 * Ported from GraphicalClient::draw_settings.
 *
 * Where the game is, what it is started with, and how loud the launcher is.
 * The first of those is why this page had to exist before the migration could
 * be called finished: a fresh install has no executable path, and until now
 * the only way to set one was the classic window.
 *
 * The language panel is here. It used to be absent, with the note that this
 * interface had no translations and a control that appeared to do something it
 * could not was worse than none. It has translations now -- from the same
 * tools/i18n_catalog.json the classic client's strings are generated from, so
 * the two cannot drift -- and it writes the same `language` key the classic
 * client reads, so the choice follows a player between front ends.
 */

interface SettingsProps {
  status: BridgeStatus;
}

type Notice = { text: string; tone: 'positive' | 'warning' | 'neutral' } | null;

// The Settings page.
export function Settings({ status }: SettingsProps) {
  const t = useT();
  const [settings, setSettings] = useState<LauncherSettings | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [notice, setNotice] = useState<Notice>(null);
  const [busy, setBusy] = useState<ReadonlySet<string>>(new Set());
  const [menuSounds, setMenuSounds] = useState(menuSoundsEnabled);
  useEffect(() => onMenuSoundsChange(setMenuSounds), []);

  // Edit buffers. Separate from `settings` because the saved value and the
  // typed value are different things -- and the preview below follows what is
  // typed, not what is saved.
  const [path, setPath] = useState('');
  const [args, setArgs] = useState('');
  const [preview, setPreview] = useState<{ commandLine: string; corrections: string[] } | null>(null);

  /**
   * The volume slider's own state, and why it is not just `settings`.
   *
   * The slider had three problems, and they compounded into "it does nothing".
   *
   *  1. It only sent the volume on pointerup. A player drags, hears no change
   *     at all during the drag, and concludes the control is dead -- which is
   *     the entire complaint. A volume slider has to be audible while moving;
   *     that is the only feedback it has.
   *  2. Every save ran through `run()`, whose `finally` calls `load()` and
   *     replaces `settings` wholesale with the launcher's answer. Mid-drag,
   *     that yanks the thumb back to the last saved value under the player's
   *     finger.
   *  3. Test played before the pending volume had been saved, so it tested the
   *     PREVIOUS level.
   *
   * Splitting the slider's value out fixes all three: `volume` is what the
   * player is doing right now and is never overwritten by a reload, while
   * `settings.soundVolume` remains what the launcher has stored.
   */
  const [volume, setVolume] = useState(0);
  // Seeded from the launcher once, and re-seeded only when the STORED value
  // moves for a reason other than this slider (mute/unmute, another window).
  // Guarded on the last value we sent so a reload triggered by our own save
  // cannot fight the drag.
  const sentVolume = useRef<number | null>(null);

  // 7 Oct 2026: every action on this page ends by reading the settings again,
  // and that read used to put the SAVED game path and launch options back
  // into the two boxes -- so text typed but not yet saved was wiped by
  // touching the volume or any switch. A box is now only refilled while it
  // still holds what the launcher last put there, or when Browse or Save has
  // just changed the saved value on purpose (takePath).
  const typedPath = useRef('');
  typedPath.current = path;
  const typedArgs = useRef('');
  typedArgs.current = args;
  const filledPath = useRef('');
  const filledArgs = useRef('');
  const takePath = useRef(false);
  // Reads the settings.
  const load = useCallback(() => {
    bridge
      .invoke('settings/get')
      .then((result) => {
        setSettings(result);
        if (takePath.current || typedPath.current === filledPath.current) setPath(result.executablePath);
        takePath.current = false;
        filledPath.current = result.executablePath;
        if (typedArgs.current === filledArgs.current) setArgs(result.launchArgs);
        filledArgs.current = result.launchArgs;
        // Adopt the stored volume only when it is not simply an echo of what
        // this slider last sent. Without the guard, the reload at the end of
        // every save re-seeds the thumb and a fast drag stutters.
        if (sentVolume.current === null || sentVolume.current === result.soundVolume) {
          setVolume(result.soundVolume);
          sentVolume.current = null;
        }
        setError(null);
      })
      .catch((reason: unknown) => {
        setError(reason instanceof Error ? reason.message : String(reason));
      });
  }, []);

  useEffect(() => {
    if (status !== 'ready') return;
    load();
  }, [status, load]);

  // The live command-line preview. Debounced, and asked of the launcher rather
  // than assembled here: what actually reaches the game is a native decision.
  const latest = useRef(args);
  latest.current = args;
  useEffect(() => {
    if (status !== 'ready') return;
    const timer = window.setTimeout(() => {
      bridge
        .invoke('settings/preview-args', { args })
        .then((result) => {
          if (latest.current === args) setPreview(result);
        })
        .catch(() => {
          if (latest.current === args) setPreview(null);
        });
    }, 200);
    return () => window.clearTimeout(timer);
  }, [args, status]);

  // 12 Oct 2026: the in-game switches now reach a game that is already open.
  // The answer says whether it took the change, so the notice says so too.
  const appliedText = (applied: SettingApplied | undefined, nextStart: string) =>
    applied === 'now'
      ? t('sys.settings.applied.now')
      : applied === 'restart'
        ? t('sys.settings.applied.restart')
        : nextStart;

  // Does one thing and shows how it went.
  const run = useCallback(
    (key: string, work: () => Promise<string>, tone: 'positive' | 'neutral' = 'positive') => {
      setBusy((previous) => new Set(previous).add(key));
      setNotice(null);
      work()
        .then((message) => {
          if (message) setNotice({ text: message, tone });
        })
        .catch((reason: unknown) => {
          setNotice({
            text: reason instanceof Error ? reason.message : String(reason),
            tone: 'warning',
          });
        })
        .finally(() => {
          setBusy((previous) => {
            const next = new Set(previous);
            next.delete(key);
            return next;
          });
          load();
        });
    },
    [load],
  );

  /**
   * Push the level to the launcher WHILE the player drags.
   *
   * Debounced at 60ms: a drag emits an input event per pointer move, and a
   * bridge round trip per pixel would flood the dispatcher. 60ms is short
   * enough that the change is heard as continuous and long enough that a
   * full-width drag is a handful of calls rather than a hundred.
   *
   * Deliberately NOT routed through `run()`: this is not a save, it produces
   * no notice, and it must not trigger the reload that `run()` ends with. The
   * durable write happens on pointerup (commitVolume below). A failure here is
   * swallowed -- the player is mid-gesture, and the commit will report it.
   */
  useEffect(() => {
    if (status !== 'ready' || settings === null || !settings.soundEnabled) return;
    if (volume === settings.soundVolume) return;
    const timer = window.setTimeout(() => {
      void bridge.invoke('settings/sound', { volume }).catch(() => {
        /* Reported by commitVolume if it is still failing when the drag ends. */
      });
    }, 60);
    return () => window.clearTimeout(timer);
    // settings.soundVolume is the comparison baseline only; re-running when
    // the whole settings object is replaced would re-send on every reload.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [volume, status, settings?.soundVolume, settings?.soundEnabled]);

  /** The durable save, at the end of the gesture. */
  const commitVolume = useCallback(() => {
    if (settings === null || volume === settings.soundVolume) return;
    sentVolume.current = volume;
    run('sound', async () => {
      const result = await bridge.invoke('settings/sound', { volume });
      // Silent on success: a notice on every drag-end is noise. The one case
      // worth saying out loud is the device refusing the level, because that
      // is the difference between "saved" and "working".
      return result.volumeApplied ? '' : result.message;
    }, 'neutral');
  }, [run, settings, volume]);

  if (status !== 'ready') {
    return (
      <Panel title={t('settings.title')}>
        <div className="empty-state">
          <p className="overline empty-state__title">{t('sys.settings.notConnected.title')}</p>
          <p className="empty-state__detail">
            {t('sys.settings.notConnected.detail')}
          </p>
        </div>
      </Panel>
    );
  }

  if (settings === null) {
    return (
      <Panel title={t('settings.title')}>
        <p className="empty-state__detail">{error ?? t('sys.settings.loading')}</p>
      </Panel>
    );
  }

  return (
    <>
      {/* Links to each section (29 Nov 2026): Settings is one long page. */}
      <nav className="settings-jump" aria-label={t('settings.title')}>
        {SETTINGS_SECTIONS.map((section) => (
          <button
            type="button"
            key={section.id}
            className="settings-jump__link"
            onClick={() => document.getElementById(section.id)?.scrollIntoView({ behavior: 'smooth', block: 'start' })}
          >
            {section.label === 'Steam' ? 'Steam' : t(section.label)}
          </button>
        ))}
      </nav>
      <Panel
        id="settings-game"
        title={t('sys.settings.game.title')}
        subtitle={t('sys.settings.game.subtitle')}
      >
        {settings.executableAuto ? (
          <>
            <p className="field-label">{t('sys.settings.game.exe')}</p>
            <p className="settings-hint">{t('sys.settings.game.auto')}</p>
            <p className="settings-hint">
              <code>{settings.executablePath}</code>
            </p>
          </>
        ) : (
        <>
        <label className="field-label" htmlFor="settings-path">
          {t('sys.settings.game.exe')}
        </label>
        <div className="settings-row">
          <input
            id="settings-path"
            className="field"
            type="text"
            value={path}
            placeholder="D:\Games\CSGO Project\CSGO Project.exe"
            spellCheck={false}
            autoComplete="off"
            onChange={(event) => setPath(event.target.value)}
          />
          <Button
            disabled={busy.has('browse')}
            onClick={() =>
              run('browse', async () => {
                const result = await bridge.invoke('settings/browse-path');
                // A file was picked: the box takes it, whatever was typed.
                if (!result.cancelled) takePath.current = true;
                // Cancelling returns no message, and `run` shows nothing for
                // an empty one -- a player who changed their mind does not
                // need to be told about it.
                return result.message;
              })
            }
          >
            {t('settings.game.browse')}
          </Button>
          <Button
            variant="primary"
            disabled={busy.has('path') || path.trim() === ''}
            onClick={() =>
              run('path', async () => {
                const result = await bridge.invoke('settings/save-path', { path: path.trim() });
                takePath.current = true;
                return result.message;
              })
            }
          >
            {t('sys.settings.save')}
          </Button>
        </div>
        <p className="settings-hint">
          {t('sys.settings.game.hint')}
        </p>
        </>
        )}

        <label className="field-label" htmlFor="settings-args">
          {t('sys.settings.args.label')}
        </label>
        <div className="settings-row">
          {/* The required flags are drawn, not typed. They are prepended at
              launch and stripped from anything pasted in, so they can never be
              passed twice -- the same rule the classic field enforces. */}
          <span className="settings-fixed" title={t('sys.settings.args.fixed')}>
            {settings.requiredArgs}
          </span>
          <input
            id="settings-args"
            className="field settings-args"
            type="text"
            value={args}
            placeholder="-high -tickrate 128 -w 1920 -h 1080"
            spellCheck={false}
            autoComplete="off"
            onChange={(event) => setArgs(event.target.value)}
          />
          <Button
            disabled={busy.has('args')}
            onClick={() =>
              run('args', async () => {
                setArgs('');
                const result = await bridge.invoke('settings/save-args', { args: '' });
                return result.message;
              }, 'neutral')
            }
          >
            {t('sys.settings.args.clear')}
          </Button>
          <Button
            variant="primary"
            disabled={busy.has('args')}
            onClick={() =>
              run('args', async () => {
                const result = await bridge.invoke('settings/save-args', { args });
                setArgs(result.args);
                return result.message;
              })
            }
          >
            {t('sys.settings.save')}
          </Button>
        </div>

        {preview && (
          <div className="settings-preview">
            <p className="settings-preview__line">
              <span className="overline">{t('sys.settings.args.startsWith')}</span>
              {/* One piece per option, so the line wraps between options
                  and never at the dash inside one ("-novi" / "d") (8 Oct 2026).
                  The spaces stay real spaces, so a copy is the exact command. */}
              <code>
                {preview.commandLine.split(' ').map((piece, index) => (
                  <Fragment key={index}>
                    {index > 0 && ' '}
                    <span className="settings-preview__piece">{piece}</span>
                  </Fragment>
                ))}
              </code>
            </p>
            {preview.corrections.length > 0 ? (
              <p className="settings-preview__note settings-preview__note--fix">
                {t('sys.settings.args.corrected').replace('{fix}', translateArgsNote(preview.corrections[0] ?? '', t))}
              </p>
            ) : (
              <p className="settings-preview__note">
                {t('sys.settings.args.help')}
              </p>
            )}
          </div>
        )}
      </Panel>

      <Panel
        id="settings-sound"
        title={t('sys.settings.sound.title')}
        subtitle={t('sys.settings.sound.subtitle')}
      >
        <div className="settings-row settings-row--sound">
          <input
            className="slider"
            type="range"
            min={0}
            max={100}
            step={1}
            value={volume}
            aria-label={t('sys.settings.sound.volume')}
            aria-valuetext={t('sys.settings.sound.percent').replace('{n}', String(volume))}
            disabled={!settings.soundEnabled}
            onChange={(event) => setVolume(Number(event.target.value))}
            // The authoritative save. onChange has already been pushing the
            // level down live (see the effect above), so by the time this runs
            // the launcher is usually already at the right volume and this is
            // the write that makes it durable.
            onPointerUp={() => commitVolume()}
            onKeyUp={() => commitVolume()}
            onBlur={() => commitVolume()}
          />
          <span className="settings-volume">
            {settings.soundEnabled ? `${volume}%` : t('sys.settings.sound.muted')}
          </span>
          <Button
            disabled={busy.has('mute')}
            onClick={() =>
              run('mute', async () => {
                const result = await bridge.invoke('settings/sound', {
                  enabled: !settings.soundEnabled,
                });
                return result.message;
              }, 'neutral')
            }
          >
            {settings.soundEnabled ? t('sys.settings.sound.mute') : t('sys.settings.sound.unmute')}
          </Button>
          {/* A normal button like Mute (29 Nov 2026): one solid blue main
              button per screen, and on Settings that is Save. */}
          <Button
            disabled={busy.has('test')}
            onClick={() =>
              // Save FIRST, then play. Testing is the one moment the player is
              // explicitly asking "is it this loud?", and answering with the
              // previous level -- which is what happened when the two calls
              // raced -- is the exact thing that made the slider look broken.
              run('test', async () => {
                const result = await bridge.invoke('settings/sound', { volume });
                await bridge.invoke('settings/sound-test');
                return result.volumeApplied
                  ? ''
                  : t('sys.settings.sound.refused');
              }, 'neutral')
            }
          >
            {t('sys.settings.sound.test')}
          </Button>
        </div>
        <p className="settings-hint">
          {t('sys.settings.sound.hint')}
        </p>
        {/* The game's own menu sounds (20 Oct 2026), under the master
            switch and volume above: muting the launcher mutes these too. */}
        <SettingSwitch
          label={t('sys.settings.sound.game')}
          hint={t('sys.settings.sound.game.hint')}
          checked={menuSounds}
          disabled={!settings.soundEnabled}
          onChange={(next) => {
            setMenuSoundsEnabled(next);
            if (next) playGameSound('press');
          }}
        />
        {settings.soundDevice === false && (
          <p className="notice notice--warning">{t('settings.noSoundDevice')}</p>
        )}
      </Panel>

      {/* Account linking lives with the other account-shaped setting on this
          page rather than in the profile menu: connecting Discord is something
          you do once and then forget, which is what Settings is for. */}
      {/* Language and currency, above the account link: they change what every
          other panel on this page READS as, so they come first. */}
      <LocalePanel />

      <DiscordPanel status={status} />

      {/* FPS sharing (23 Dec 2026): only while the host collects FPS. */}
      <FpsSharePanel status={status} />

      {/* Admins only; renders nothing for anyone else. Each admin's own switch
          for the boosted unbox odds -- the host-wide master lives on the Admin
          page. It sits here because it is a personal option, not a moderation
          act: it changes what THIS account rolls and nothing about anybody
          else. */}

      <Panel id="settings-ingame" title={t('sys.settings.ingame.title')} subtitle={t('sys.settings.ingame.subtitle')}>
        {/* Each option is a row with a switch that says On or Off (8 Oct
            2026). They were pill buttons whose only sign of being on was
            blue instead of grey. */}
        <SettingSwitch
          label={t('sys.settings.floats')}
          hint={t('sys.settings.floats.hint')}
          checked={settings.itemFloats}
          disabled={busy.has('floats')}
          onChange={() =>
            run('floats', async () => {
              const result = await bridge.invoke('settings/item-floats', {
                enabled: !settings.itemFloats,
              });
              return appliedText(result.applied, result.message);
            }, 'neutral')
          }
        />
        <SettingSwitch
          label={t('sys.settings.buygrid')}
          hint={t('sys.settings.buygrid.hint')}
          checked={settings.buyGrid !== false}
          disabled={busy.has('buyGrid')}
          onChange={() =>
            run('buyGrid', async () => {
              const result = await bridge.invoke('settings/buy-grid', {
                enabled: settings.buyGrid === false,
              });
              return appliedText(result.applied, result.message);
            }, 'neutral')
          }
        />
        <SettingSwitch
          label={t('sys.settings.lockcursor')}
          hint={t('sys.settings.lockcursor.hint')}
          checked={settings.lockCursor !== false}
          disabled={busy.has('lockCursor')}
          onChange={() =>
            run('lockCursor', async () => {
              const result = await bridge.invoke('settings/lock-cursor', {
                enabled: settings.lockCursor === false,
              });
              return result.message;
            }, 'neutral')
          }
        />
        <SettingSwitch
          label={t('sys.settings.watermark')}
          hint={t('sys.settings.watermark.hint')}
          checked={settings.watermark !== false}
          disabled={busy.has('watermark')}
          onChange={() =>
            run('watermark', async () => {
              const on = settings.watermark === false;
              const result = await bridge.invoke('settings/watermark', { enabled: on });
              return appliedText(
                result.applied,
                on ? t('sys.settings.watermark.done.on') : t('sys.settings.watermark.done.off'),
              );
            }, 'neutral')
          }
        />
        <SettingSwitch
          label={t('sys.settings.watermarkalways')}
          hint={t('sys.settings.watermarkalways.hint')}
          checked={settings.watermark !== false && settings.watermarkAlways !== false}
          disabled={busy.has('watermarkAlways') || settings.watermark === false}
          onChange={() =>
            run('watermarkAlways', async () => {
              const on = settings.watermarkAlways === false;
              const result = await bridge.invoke('settings/watermark-always', { enabled: on });
              return appliedText(
                result.applied,
                on ? t('sys.settings.watermarkalways.done.on') : t('sys.settings.watermarkalways.done.off'),
              );
            }, 'neutral')
          }
        />
        <SettingSwitch
          label={t('sys.settings.record')}
          hint={t('sys.settings.record.hint')}
          checked={settings.recordMatches !== false}
          disabled={busy.has('recordMatches')}
          onChange={() =>
            run('recordMatches', async () => {
              const on = settings.recordMatches === false;
              const result = await bridge.invoke('settings/record-matches', { enabled: on });
              return appliedText(
                result.applied,
                on ? t('sys.settings.record.done.on') : t('sys.settings.record.done.off'),
              );
            }, 'neutral')
          }
        />
        {/* For players on a bad connection (the owner, Q263). Off by default and
            never switched by the launcher itself. */}
        {settings.smoothPlayers !== undefined && (
          <SettingSwitch
            label={t('sys.settings.smooth')}
            hint={settings.ownInterp && settings.smoothPlayers ? t('sys.settings.smooth.own') : t('sys.settings.smooth.hint')}
            checked={settings.smoothPlayers === true}
            disabled={busy.has('smoothPlayers')}
            onChange={() =>
              run('smoothPlayers', async () => {
                const on = settings.smoothPlayers !== true;
                await bridge.invoke('settings/smooth-players', { enabled: on });
                if (!on) return t('sys.settings.smooth.done.off');
                return settings.ownInterp ? t('sys.settings.smooth.own') : t('sys.settings.smooth.done.on');
              }, 'neutral')
            }
          />
        )}
      </Panel>

      {/* Keep running in the system tray when closed (14 Nov 2026). On by
          default; applies straight away. */}
      <Panel id="settings-launcher" title={t('sys.settings.launcher.title')} subtitle={t('sys.settings.launcher.subtitle')}>
        <SettingSwitch
          label={t('sys.settings.tray')}
          hint={t('sys.settings.tray.hint')}
          checked={settings.closeToTray !== false}
          disabled={busy.has('closeToTray')}
          onChange={() =>
            run('closeToTray', async () => {
              const on = settings.closeToTray === false;
              await bridge.invoke('settings/close-to-tray', { enabled: on });
              return on ? t('sys.settings.tray.done.on') : t('sys.settings.tray.done.off');
            }, 'neutral')
          }
        />
        {/* The "come and play" card (18 Nov 2026). On by default. */}
        <SettingSwitch
          label={t('sys.settings.idleNudge')}
          hint={t('sys.settings.idleNudge.hint')}
          checked={settings.idleNudge !== false}
          disabled={busy.has('idleNudge')}
          onChange={() =>
            run('idleNudge', async () => {
              const on = settings.idleNudge === false;
              await bridge.invoke('settings/idle-nudge', { enabled: on });
              return on ? t('sys.settings.idleNudge.done.on') : t('sys.settings.idleNudge.done.off');
            }, 'neutral')
          }
        />
        {/* Faster into matches (18 Nov 2026): open the game when a match is
            found and join as soon as the server is ready. On by default. */}
        <SettingSwitch
          label={t('sys.settings.fastJoin')}
          hint={t('sys.settings.fastJoin.hint')}
          checked={settings.fastJoin !== false}
          disabled={busy.has('fastJoin')}
          onChange={() =>
            run('fastJoin', async () => {
              const on = settings.fastJoin === false;
              await bridge.invoke('settings/fast-join', { enabled: on });
              return on ? t('sys.settings.fastJoin.done.on') : t('sys.settings.fastJoin.done.off');
            }, 'neutral')
          }
        />
      </Panel>

      <Panel
        id="settings-steam"
        title="Steam"
        subtitle={t('sys.settings.steam.subtitle')}
      >
        <SettingSwitch
          label={t('sys.settings.steam.bridge')}
          hint={t('sys.settings.steam.hint')}
          checked={settings.steamBridge}
          disabled={busy.has('bridge')}
          onChange={() =>
            run('bridge', async () => {
              const result = await bridge.invoke('settings/steam-bridge', {
                enabled: !settings.steamBridge,
              });
              return result.message;
            }, 'neutral')
          }
        />
      </Panel>

      {notice && <p className={`notice notice--${notice.tone}`}>{notice.text}</p>}
      {error && <p className="notice notice--warning">{error}</p>}
    </>
  );
}

/* The row of links at the top of Settings (29 Nov 2026), in page order. */
const SETTINGS_SECTIONS: { id: string; label: MessageKey | 'Steam' }[] = [
  { id: 'settings-game', label: 'sys.settings.game.title' },
  { id: 'settings-sound', label: 'sys.settings.sound.title' },
  { id: 'settings-language', label: 'settings.language.section' },
  { id: 'settings-discord', label: 'discord.title' },
  { id: 'settings-ingame', label: 'sys.settings.ingame.title' },
  { id: 'settings-launcher', label: 'sys.settings.launcher.title' },
  { id: 'settings-steam', label: 'Steam' },
];
