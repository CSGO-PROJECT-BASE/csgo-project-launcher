import { useEffect, useRef, useState } from 'react';
import { createPortal } from 'react-dom';

import { bridge } from '../bridge/bridge';
import type { ItemPreview, StickerPlacement } from '../bridge/types';
import { useT } from '../i18n/i18n';
import { InspectFacts } from './itemPreview/InspectFacts';
import type { InspectDetail } from './itemPreview/InspectFacts';
import { OwnershipStrip } from './itemPreview/OwnershipStrip';
import './ItemPreview3D.css';

/**
 * The 3D item preview window: the weapon, in its finish, to turn over.
 *
 * Everything it shows is read out of the player's own game files by the
 * launcher (`items/preview`), so nothing is downloaded and a modded model or
 * texture shows up as the game would draw it. The first open of a weapon
 * converts its textures and takes a moment; later opens come from the cache.
 *
 * three.js lives in ./itemPreview/scene.ts and is imported on first use, so
 * the launcher does not pay for a 3D engine until somebody asks for one.
 */

export type ItemPreviewSource =
  | { itemId: number }
  | {
      name: string;
      floatValue?: number | null;
      pattern?: number | null;
      stickers?: { slot: number; kit: number; wear: number; placement?: StickerPlacement }[];
      statTrak?: boolean;
      statTrakKills?: number;
    };

interface ItemPreview3DProps {
  source: ItemPreviewSource;
  /** Shown in the header while the preview loads, and after. */
  title: string;
  subtitle?: string;
  /**
   * The host's id for the item, when it has one: draws the ownership strip
   * (who holds it, and who held it before) in the corner of the view.
   */
  dbItemId?: number;
  /** The float, its medal and the stickers, read out under the view. */
  detail?: InspectDetail;
  onClose: () => void;
  /**
   * The sticker studio (21 Oct 2026): set for the player's own guns, and
   * draws the button that opens the studio on this item in place of the
   * inspect.
   */
  onStudio?: () => void;
}

type Phase =
  | { kind: 'loading' }
  | { kind: 'ready'; notes: string[]; approximate: boolean }
  | { kind: 'error'; message: string };

// The window that shows one item in 3D.
export function ItemPreview3D({ source, title, subtitle, dbItemId, detail, onClose, onStudio }: ItemPreview3DProps) {
  const t = useT();
  const hostRef = useRef<HTMLDivElement>(null);
  const handleRef = useRef<{ resetView(): void; dispose(): void } | null>(null);
  const [phase, setPhase] = useState<Phase>({ kind: 'loading' });

  // The source object is rebuilt by the parent on every render; key the
  // effect on what it says, not on its identity.
  const sourceKey = JSON.stringify(source);

  useEffect(() => {
    let cancelled = false;
    setPhase({ kind: 'loading' });

    (async () => {
      const scene = await import('./itemPreview/scene');
      if (!scene.webglSupported()) {
        throw new scene.PreviewUnsupportedError('no WebGL 2 / S3TC');
      }
      const data: ItemPreview = await bridge.invoke('items/preview', JSON.parse(sourceKey) as ItemPreviewSource);
      if (cancelled || !hostRef.current) return;
      // Told when this window is closed mid-load, so it stops there instead
      // of finishing a preview nobody will see.
      const handle = await scene.mountPreview(hostRef.current, data, () => cancelled);
      if (cancelled) {
        handle.dispose();
        return;
      }
      handleRef.current = handle;
      const painted = data.paint !== null && data.materials.some((m) => m.painted);
      // Custom paint jobs and gunsmith finishes are the artwork itself and
      // come out close; every other style is recoloured by an approximation.
      const approximate = painted && data.paint !== null && ![7, 9].includes(data.paint.style);
      setPhase({ kind: 'ready', notes: data.notes, approximate });
    })().catch(async (error: unknown) => {
      if (cancelled) return;
      const scene = await import('./itemPreview/scene').catch(() => null);
      if (scene && error instanceof scene.PreviewUnsupportedError) {
        setPhase({ kind: 'error', message: t('itm.preview.noWebgl') });
        return;
      }
      const message = error instanceof Error ? error.message : String(error);
      setPhase({ kind: 'error', message });
    });

    return () => {
      cancelled = true;
      handleRef.current?.dispose();
      handleRef.current = null;
    };
    // t is stable per language; a language change mid-preview needs no reload.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [sourceKey]);

  // Escape closes, like every other window in the launcher. Taken in the
  // capture phase and stopped there, so the window this one opened over (a
  // trade confirmation, say) does not close with it.
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key !== 'Escape') return;
      event.stopPropagation();
      onClose();
    };
    document.addEventListener('keydown', onKeyDown, true);
    return () => document.removeEventListener('keydown', onKeyDown, true);
  }, [onClose]);

  return createPortal(
    <div
      className="preview3d"
      role="dialog"
      aria-modal="true"
      aria-label={title}
      onMouseDown={(event) => {
        if (event.target === event.currentTarget) onClose();
      }}
    >
      <div className="preview3d__card">
        <header className="preview3d__head">
          <div className="preview3d__titles">
            <h2 className="preview3d__title">{title}</h2>
            {subtitle && <p className="preview3d__subtitle">{subtitle}</p>}
          </div>
          <div className="preview3d__actions">
            {phase.kind === 'ready' && onStudio && (
              <button type="button" className="preview3d__button preview3d__button--accent" onClick={onStudio}>
                {t('studio.open')}
              </button>
            )}
            {phase.kind === 'ready' && (
              <button type="button" className="preview3d__button" onClick={() => handleRef.current?.resetView()}>
                {t('itm.preview.reset')}
              </button>
            )}
            <button
              type="button"
              className="preview3d__close"
              onClick={onClose}
              aria-label={t('itm.preview.close')}
              title={t('itm.preview.close')}
            >
              &#x2715;
            </button>
          </div>
        </header>

        <div className="preview3d__stage">
          <div className="preview3d__canvas" ref={hostRef} />
          {phase.kind === 'loading' && (
            <div className="preview3d__overlay">
              <span className="preview3d__spinner" aria-hidden="true" />
              {t('itm.preview.loading')}
            </div>
          )}
          {phase.kind === 'error' && (
            <div className="preview3d__overlay preview3d__overlay--error">
              <strong>{t('itm.preview.failed')}</strong>
              <span>{phase.message}</span>
            </div>
          )}
          {dbItemId !== undefined && dbItemId > 0 && phase.kind !== 'error' && <OwnershipStrip dbItemId={dbItemId} />}
        </div>

        {detail && <InspectFacts detail={detail} name={title} dbItemId={dbItemId} />}

        <footer className="preview3d__foot">
          <span>{t('itm.preview.hint')}</span>
          {phase.kind === 'ready' && phase.approximate && (
            <span className="preview3d__note">{t('itm.preview.approx')}</span>
          )}
          {phase.kind === 'ready' && phase.notes.length > 0 && (
            <span className="preview3d__note preview3d__note--warn" title={phase.notes.join('\n')}>
              {t('itm.preview.missing')}
            </span>
          )}
        </footer>
      </div>
    </div>,
    document.body,
  );
}
