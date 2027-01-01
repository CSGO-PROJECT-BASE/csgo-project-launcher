import { useEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { bridge } from '../bridge/bridge';
import { useT } from '../i18n/i18n';
import type { LoadoutPreviewHandle } from './itemPreview/loadoutScene';
import './LoadoutPreview3D.css';

/**
 * The Loadout combo (20 Oct 2026): a weapon in its skin, held in the side's
 * gloves, seen the way the player sees it in a match. It opens on the draw,
 * settles into the idle, and F (or the button) plays the inspect.
 * viewmodel_fov is on a slider and remembered on this machine.
 *
 * The launcher poses and merges the models (items/preview-loadout); the
 * drawing and the animation are itemPreview/loadoutScene.ts, which three.js
 * is loaded for on first use.
 */

interface LoadoutPreview3DProps {
  weaponItemId: number;
  /** 0: the side's own gloves. */
  gloveItemId: number;
  team: 'T' | 'CT';
  title: string;
  subtitle: string;
  onClose: () => void;
}

const FOV_KEY = 'cs.viewmodelFov';
const FOV_DEFAULT = 60;

function storedFov(): number {
  try {
    const value = Number(window.localStorage.getItem(FOV_KEY));
    return value >= 54 && value <= 68 ? value : FOV_DEFAULT;
  } catch {
    return FOV_DEFAULT;
  }
}

type Phase = { kind: 'loading' } | { kind: 'ready' } | { kind: 'error'; message: string };

// Shows a gun, gloves and an agent together in first person.
export function LoadoutPreview3D({ weaponItemId, gloveItemId, team, title, subtitle, onClose }: LoadoutPreview3DProps) {
  const t = useT();
  const hostRef = useRef<HTMLDivElement>(null);
  const handleRef = useRef<LoadoutPreviewHandle | null>(null);
  const [phase, setPhase] = useState<Phase>({ kind: 'loading' });
  const [fov, setFov] = useState(storedFov);
  const [canInspect, setCanInspect] = useState(false);

  useEffect(() => {
    let cancelled = false;
    setPhase({ kind: 'loading' });
    (async () => {
      const scene = await import('./itemPreview/loadoutScene');
      const data = await bridge.invoke('items/preview-loadout', { weaponItemId, gloveItemId, team });
      if (cancelled || !hostRef.current) return;
      const handle = await scene.mountLoadoutPreview(hostRef.current, data, () => cancelled);
      if (cancelled) {
        handle.dispose();
        return;
      }
      handleRef.current = handle;
      handle.setFov(storedFov());
      setCanInspect(handle.canInspect);
      setPhase({ kind: 'ready' });
    })().catch((reason: unknown) => {
      if (cancelled) return;
      setPhase({ kind: 'error', message: reason instanceof Error ? reason.message : String(reason) });
    });
    return () => {
      cancelled = true;
      handleRef.current?.dispose();
      handleRef.current = null;
    };
  }, [weaponItemId, gloveItemId, team]);

  useEffect(() => {
    handleRef.current?.setFov(fov);
    try {
      window.localStorage.setItem(FOV_KEY, String(fov));
    } catch {
      // Not remembered; the slider still works.
    }
  }, [fov]);

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') {
        onClose();
        return;
      }
      // F, as in game -- unless a field has the keyboard.
      const target = event.target as HTMLElement | null;
      const typing = target !== null && ((target.tagName === 'INPUT' && (target as HTMLInputElement).type !== 'range') || target.isContentEditable);
      if (typing) return;
      if ((event.key === 'f' || event.key === 'F') && !event.repeat && !event.ctrlKey && !event.metaKey && !event.altKey) {
        if (handleRef.current?.inspect()) event.preventDefault();
      }
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [onClose]);

  return createPortal(
    <div
      className="lo-view"
      role="dialog"
      aria-modal="true"
      aria-labelledby="lo-view-title"
      onMouseDown={(event) => {
        if (event.target === event.currentTarget) onClose();
      }}
    >
      <div className="lo-view__card" data-game-sound="quiet">
        <header className="lo-view__head">
          <div className="lo-view__titles">
            <h2 id="lo-view-title" className="lo-view__title">{title}</h2>
            <p className="lo-view__subtitle">{subtitle}</p>
          </div>
          <button type="button" className="lo-view__close" onClick={onClose} aria-label={t('am.close')}>
            ×
          </button>
        </header>
        <div className="lo-view__stage" ref={hostRef}>
          {phase.kind === 'loading' && <p className="lo-view__status">{t('lo.view.preparing')}</p>}
          {phase.kind === 'error' && <p className="lo-view__status lo-view__status--error">{phase.message}</p>}
        </div>
        <footer className="lo-view__bar">
          <label className="lo-view__fov">
            <span className="lo-view__fov-label">{t('lo.view.fov')}</span>
            <input
              type="range"
              min={54}
              max={68}
              step={1}
              value={fov}
              onChange={(event) => setFov(Number(event.target.value))}
            />
            <span className="lo-view__fov-value">{fov}</span>
          </label>
          <button
            type="button"
            className="lo-view__inspect"
            disabled={phase.kind !== 'ready' || !canInspect}
            onClick={() => handleRef.current?.inspect()}
          >
            {t('lo.view.inspect')}
            <kbd className="lo-view__key">F</kbd>
          </button>
        </footer>
      </div>
    </div>,
    document.body,
  );
}
