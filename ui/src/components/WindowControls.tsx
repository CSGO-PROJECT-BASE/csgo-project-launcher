import { windowControls } from '../window';
import { useT } from '../i18n/i18n';
import './WindowControls.css';

/**
 * Minimise / maximise / close. Drawn as SVG rather than set in Segoe MDL2 so
 * the strokes line up with the rest of the UI at any DPI and do not depend on
 * a system font being present.
 *
 * Sized and spaced to Windows' own caption buttons (46x32 logical) so the
 * window feels native even though every pixel of it is ours. The CSS is what
 * enforces that -- see WindowControls.css, where the row is pinned to the top
 * of the header rather than stretched down it.
 */
export function WindowControls() {
  const t = useT();
  return (
    <div className="caption-buttons">
      <button
        type="button"
        className="caption-button"
        aria-label={t('window.minimise')}
        onClick={windowControls.minimize}
      >
        <svg width="10" height="10" viewBox="0 0 10 10" aria-hidden="true">
          <path d="M0 5h10" stroke="currentColor" strokeWidth="1" />
        </svg>
      </button>
      <button
        type="button"
        className="caption-button"
        aria-label={t('window.maximise')}
        onClick={windowControls.toggleMaximize}
      >
        <svg width="10" height="10" viewBox="0 0 10 10" aria-hidden="true">
          <rect x="0.5" y="0.5" width="9" height="9" fill="none" stroke="currentColor" strokeWidth="1" />
        </svg>
      </button>
      <button
        type="button"
        className="caption-button caption-button--close"
        aria-label={t('window.close')}
        onClick={windowControls.close}
      >
        <svg width="10" height="10" viewBox="0 0 10 10" aria-hidden="true">
          <path d="M0 0l10 10M10 0L0 10" stroke="currentColor" strokeWidth="1" />
        </svg>
      </button>
    </div>
  );
}
