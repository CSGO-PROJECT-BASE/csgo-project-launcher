import { useCallback, useEffect, useLayoutEffect, useRef, useState } from 'react';
import type { ReactNode } from 'react';
import { createPortal } from 'react-dom';

import type { MessageKey } from '../i18n/catalog';
import './InventoryFilterBar.css';

/**
 * The pieces every filter bar is made of: a pill with its pop-out, a tick box
 * row, and a pair of "from" and "to" boxes. Moved out of
 * InventoryFilterPanel.tsx on 19 Dec 2026 so the Skin Database can use the
 * same ones.
 */

function Chevron() {
  return (
    <svg className="fbar__chev" width="10" height="10" viewBox="0 0 12 12" aria-hidden="true" focusable="false">
      <path d="M2.5 4.5 6 8l3.5-3.5" fill="none" stroke="currentColor" strokeWidth="1.8" strokeLinecap="round" strokeLinejoin="round" />
    </svg>
  );
}

export function Tick() {
  return (
    <svg width="12" height="12" viewBox="0 0 12 12" aria-hidden="true" focusable="false">
      <path d="M2.5 6.2 5 8.6l4.5-5" fill="none" stroke="currentColor" strokeWidth="1.9" strokeLinecap="round" strokeLinejoin="round" />
    </svg>
  );
}

/**
 * One pill and its pop-out. The pop-out is portalled to <body> and placed
 * under the pill (the same way the launcher's dropdowns are), so a dialog's
 * scrolling body cannot cut it off. A click outside, Escape, a resize or a
 * scroll elsewhere closes it.
 */
export function FilterPill<Id extends string>({
  id,
  label,
  summary,
  active,
  open,
  onOpen,
  onClose,
  onClear,
  clearLabel,
  wide,
  children,
}: {
  id: Id;
  label: string;
  summary: string | null;
  active: boolean;
  open: boolean;
  onOpen: (id: Id | null) => void;
  onClose: () => void;
  onClear: () => void;
  clearLabel: string;
  wide?: boolean;
  children: ReactNode;
}) {
  const anchor = useRef<HTMLDivElement>(null);
  const pop = useRef<HTMLDivElement>(null);
  const [place, setPlace] = useState<{ top: number; left: number; maxHeight: number } | null>(null);

  const measure = useCallback(() => {
    const element = anchor.current;
    if (!element) return;
    const rect = element.getBoundingClientRect();
    const width = wide ? 360 : 280;
    const left = Math.max(8, Math.min(rect.left, window.innerWidth - width - 8));
    setPlace({ top: rect.bottom + 6, left, maxHeight: Math.max(200, window.innerHeight - rect.bottom - 20) });
  }, [wide]);

  useLayoutEffect(() => {
    if (open) measure();
  }, [open, measure]);

  useEffect(() => {
    if (!open) return undefined;
    const onPointerDown = (event: PointerEvent) => {
      const target = event.target as Node;
      if (anchor.current?.contains(target) || pop.current?.contains(target)) return;
      // A dropdown opened from inside the pop-out lives in its own portal.
      if (target instanceof Element && target.closest('.select__list')) return;
      onClose();
    };
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') {
        event.stopPropagation();
        onClose();
      }
    };
    const onScroll = (event: Event) => {
      if (pop.current && event.target instanceof Node && pop.current.contains(event.target)) return;
      measure();
    };
    document.addEventListener('pointerdown', onPointerDown, true);
    document.addEventListener('keydown', onKey, true);
    document.addEventListener('scroll', onScroll, true);
    window.addEventListener('resize', onClose);
    return () => {
      document.removeEventListener('pointerdown', onPointerDown, true);
      document.removeEventListener('keydown', onKey, true);
      document.removeEventListener('scroll', onScroll, true);
      window.removeEventListener('resize', onClose);
    };
  }, [open, onClose, measure]);

  return (
    <div ref={anchor} className={`fbar__pill${active ? ' fbar__pill--on' : ''}${open ? ' fbar__pill--open' : ''}`}>
      <button
        type="button"
        className="fbar__pill-main"
        aria-expanded={open}
        aria-haspopup="dialog"
        onClick={() => onOpen(open ? null : id)}
      >
        <span className="fbar__pill-name">{label}</span>
        {summary && <span className="fbar__pill-value">{summary}</span>}
        <Chevron />
      </button>
      {active && (
        <button type="button" className="fbar__pill-x" aria-label={`${clearLabel}: ${label}`} title={clearLabel} onClick={onClear}>
          <svg width="10" height="10" viewBox="0 0 10 10" aria-hidden="true" focusable="false">
            <path d="M2 2l6 6M8 2 2 8" stroke="currentColor" strokeWidth="1.7" strokeLinecap="round" />
          </svg>
        </button>
      )}
      {open &&
        place &&
        createPortal(
          <div
            ref={pop}
            className={`fbar__pop${wide ? ' fbar__pop--wide' : ''}`}
            style={{ top: place.top, left: place.left, maxHeight: place.maxHeight }}
            role="dialog"
            aria-label={label}
            data-no-drag
          >
            {children}
          </div>,
          document.body,
        )}
    </div>
  );
}

/** A row in a pop-out's list: a tick box, the words, an optional count. */
export function OptionRow({
  on,
  onClick,
  children,
  count,
  swatch,
  radio,
}: {
  on: boolean;
  onClick: () => void;
  children: ReactNode;
  count?: number;
  swatch?: string;
  radio?: boolean;
}) {
  return (
    <button
      type="button"
      className={`fbar__opt${on ? ' fbar__opt--on' : ''}${radio ? ' fbar__opt--radio' : ''}`}
      aria-pressed={on}
      onClick={onClick}
    >
      <span className="fbar__box">{on && <Tick />}</span>
      {swatch && <span className="fbar__swatch" style={{ background: swatch }} />}
      <span className="fbar__opt-text">{children}</span>
      {count !== undefined && <span className="fbar__count">{count.toLocaleString()}</span>}
    </button>
  );
}

export function RangeInputs({
  min,
  max,
  minPlaceholder,
  maxPlaceholder,
  prefix,
  onMin,
  onMax,
  t,
}: {
  min: string;
  max: string;
  minPlaceholder: string;
  maxPlaceholder: string;
  prefix?: string;
  onMin: (v: string) => void;
  onMax: (v: string) => void;
  t: (key: MessageKey) => string;
}) {
  return (
    <div className="fbar__range">
      <label className="fbar__range-box">
        <span className="fbar__range-cap">{t('itm.flt.min')}</span>
        <span className="fbar__range-field">
          {prefix && <span className="fbar__range-prefix">{prefix}</span>}
          <input className="fbar__num" inputMode="decimal" placeholder={minPlaceholder} value={min} onChange={(e) => onMin(e.target.value)} />
        </span>
      </label>
      <span className="fbar__range-dash" aria-hidden="true">–</span>
      <label className="fbar__range-box">
        <span className="fbar__range-cap">{t('itm.flt.max')}</span>
        <span className="fbar__range-field">
          {prefix && <span className="fbar__range-prefix">{prefix}</span>}
          <input className="fbar__num" inputMode="decimal" placeholder={maxPlaceholder} value={max} onChange={(e) => onMax(e.target.value)} />
        </span>
      </label>
    </div>
  );
}
