import { useCallback, useEffect, useRef, useState } from 'react';

import { assetUrl } from '../assets';
import { useT } from '../i18n/i18n';
import './CopyButton.css';

/**
 * Copies a short string to the clipboard and says so.
 *
 * Written for invite codes, which exist to be pasted somewhere else -- into a
 * Discord message, into a DM. Reading eight characters off the screen and
 * retyping them is where an invite code gets mistyped, and a mistyped
 * single-use code is a support ticket.
 *
 * WHY THE FALLBACK. `navigator.clipboard.writeText` needs a secure context.
 * The launcher's WebView2 serves the UI from an https virtual host, so it is
 * available there -- but `npm run dev` is http://localhost, and a control that
 * silently does nothing in development is a control nobody notices is broken.
 * The execCommand path is deprecated and works everywhere, which is exactly
 * the trade a fallback is for.
 *
 * The confirmation is on the button itself rather than a toast: it belongs
 * beside the thing that was copied, and a toast for an action this small is a
 * notification about a keystroke.
 */
export function CopyButton({
  value,
  label,
  title,
}: {
  value: string;
  /** Overridden where the button sits alone and needs to name what it copies. */
  label?: string;
  title?: string;
}) {
  const t = useT();
  const [copied, setCopied] = useState(false);
  const timer = useRef<number | undefined>(undefined);

  // The timeout must not fire into an unmounted component -- an admin who
  // copies a code and immediately navigates away would otherwise get a React
  // warning for their trouble.
  useEffect(() => () => window.clearTimeout(timer.current), []);

  const copy = useCallback(() => {
    const done = () => {
      setCopied(true);
      window.clearTimeout(timer.current);
      // Long enough to read, short enough that the button is ready again
      // before somebody wants to copy the next code.
      timer.current = window.setTimeout(() => setCopied(false), 1600);
    };

    if (navigator.clipboard?.writeText) {
      navigator.clipboard.writeText(value).then(done).catch(() => {
        // Falls through to the same path a non-secure context takes rather
        // than leaving the button inert.
        legacyCopy(value) && done();
      });
      return;
    }
    if (legacyCopy(value)) done();
  }, [value]);

  return (
    <button
      type="button"
      className={`copy${copied ? ' copy--done' : ''}`}
      title={title ?? t('sys.copy.title').replace('{value}', value)}
      // The label changes under the pointer, so the accessible name has to be
      // the stable one or a screen reader announces a moving target.
      aria-label={title ?? t('sys.copy.title').replace('{value}', value)}
      onClick={copy}
    >
      <img
        className="copy__icon"
        src={assetUrl('icon_copy.png')}
        alt=""
        aria-hidden="true"
        draggable={false}
      />
      <span className="copy__label">
        {copied ? t('common.copied') : (label ?? t('common.copy'))}
      </span>
    </button>
  );
}

/**
 * document.execCommand('copy'), for the non-secure-context case.
 *
 * Off-screen rather than `display: none`: a hidden element cannot be selected,
 * and an unselected textarea copies nothing. `readOnly` stops the mobile
 * keyboard appearing, and the fixed position stops the page scrolling to it.
 */
function legacyCopy(value: string): boolean {
  try {
    const field = document.createElement('textarea');
    field.value = value;
    field.setAttribute('readonly', '');
    field.style.position = 'fixed';
    field.style.top = '-1000px';
    document.body.appendChild(field);
    field.select();
    const ok = document.execCommand('copy');
    document.body.removeChild(field);
    return ok;
  } catch {
    return false;
  }
}
