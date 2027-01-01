import { useCallback, useEffect, useId, useLayoutEffect, useMemo, useRef, useState } from 'react';
import type { CSSProperties, KeyboardEvent } from 'react';
import { createPortal } from 'react-dom';

import './Select.css';

/**
 * The launcher's own dropdown.
 *
 * Every picker used to be a native <select>. The closed control could be
 * dressed to match the page, but the OPEN list is drawn by Chromium in the
 * platform's own style -- square, system-grey highlight, no spacing -- and it
 * sat in the middle of a dark rounded launcher looking like a dialog from
 * another program. This draws the list itself: same surface, border, radius
 * and shadow as every other popover here, an accent check on the current
 * value, and a hover the same colour as every other row.
 *
 * What the native control gave for free is kept on purpose:
 *
 *  - Keyboard: Up/Down move, Home/End jump, Enter or Space pick, Escape
 *    closes, typing a letter jumps to the next option starting with it. Focus
 *    STAYS on the trigger while the list is open (aria-activedescendant names
 *    the highlighted row), so Tab leaves the control the way it always did.
 *  - It never clips. The list is portalled to <body> and positioned fixed
 *    from the trigger's rectangle, so a panel's overflow cannot cut it off,
 *    and it opens upward when the space below is short.
 *  - It does not drag the window. The trigger is a <button>, which window.ts
 *    already exempts from the title-bar drag, and the list carries
 *    data-no-drag for the same reason.
 *
 * Values are strings, as a <select>'s are: a caller that stores a number
 * converts at the edge, exactly as it did with event.target.value.
 */

export interface SelectOption {
  value: string;
  label: string;
  /** A quieter second line, for a date range or a symbol beside a code. */
  hint?: string;
  disabled?: boolean;
}

interface SelectProps {
  value: string;
  options: readonly SelectOption[];
  onChange: (value: string) => void;
  /** Applied to the trigger, which wears `.field` unless `variant` is quiet. */
  className?: string;
  id?: string;
  disabled?: boolean;
  title?: string;
  'aria-label'?: string;
  /**
   * 'field' is the standard control; 'quiet' is borderless text with a
   * chevron, for a picker that lives inside another object (the wallet pill).
   */
  variant?: 'field' | 'quiet';
  /** Which edge of the trigger the list lines up with. */
  align?: 'start' | 'end';
}

interface Placement {
  top: number;
  left: number;
  minWidth: number;
  maxHeight: number;
  above: boolean;
}

/** Space between the trigger and the list, and the list and the window edge. */
const GAP = 4;
const EDGE = 8;
const MAX_LIST_HEIGHT = 320;

// The small arrow of a drop-down list.
function Chevron({ open }: { open: boolean }) {
  return (
    <svg
      className={`select__chevron${open ? ' select__chevron--open' : ''}`}
      width="12"
      height="12"
      viewBox="0 0 12 12"
      aria-hidden="true"
      focusable="false"
    >
      <path
        d="M2.5 4.5 6 8l3.5-3.5"
        fill="none"
        stroke="currentColor"
        strokeWidth="1.6"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

export function Select({
  value,
  options,
  onChange,
  className,
  id,
  disabled = false,
  title,
  'aria-label': ariaLabel,
  variant = 'field',
  align = 'start',
}: SelectProps) {
  const generatedId = useId();
  const listId = `${id ?? generatedId}-list`;
  const trigger = useRef<HTMLButtonElement>(null);
  const list = useRef<HTMLUListElement>(null);

  const [open, setOpen] = useState(false);
  const [placement, setPlacement] = useState<Placement | null>(null);
  const [active, setActive] = useState(-1);
  const typed = useRef({ text: '', at: 0 });

  const selectedIndex = useMemo(() => options.findIndex((o) => o.value === value), [options, value]);
  const selected = selectedIndex >= 0 ? options[selectedIndex] : undefined;

  const place = useCallback(() => {
    const anchor = trigger.current;
    if (!anchor) return;
    const rect = anchor.getBoundingClientRect();
    const below = window.innerHeight - rect.bottom - GAP - EDGE;
    const aboveSpace = rect.top - GAP - EDGE;
    // Open upward only when the space below is too short for the list AND
    // there is more room above: a list that flips for no reason is confusing.
    const wanted = Math.min(MAX_LIST_HEIGHT, options.length * 36 + 8);
    const above = below < wanted && aboveSpace > below;
    const maxHeight = Math.max(120, Math.min(MAX_LIST_HEIGHT, above ? aboveSpace : below));
    setPlacement({
      top: above ? rect.top - GAP : rect.bottom + GAP,
      left: align === 'end' ? rect.right : rect.left,
      minWidth: rect.width,
      maxHeight,
      above,
    });
  }, [align, options.length]);

  const close = useCallback(() => {
    setOpen(false);
    setActive(-1);
  }, []);

  const show = useCallback(() => {
    if (disabled || options.length === 0) return;
    place();
    setActive(selectedIndex >= 0 ? selectedIndex : options.findIndex((o) => !o.disabled));
    setOpen(true);
  }, [disabled, options, place, selectedIndex]);

  const pick = useCallback(
    (index: number) => {
      const option = options[index];
      if (!option || option.disabled) return;
      close();
      if (option.value !== value) onChange(option.value);
      trigger.current?.focus();
    },
    [close, onChange, options, value],
  );

  // Anything that would leave the list floating over the wrong place closes
  // it: a click elsewhere, the window losing focus, a resize, or a scroll
  // anywhere but inside the list itself.
  useEffect(() => {
    if (!open) return;
    const onPointerDown = (event: PointerEvent) => {
      const target = event.target as Node;
      if (trigger.current?.contains(target) || list.current?.contains(target)) return;
      close();
    };
    const onScroll = (event: Event) => {
      if (list.current && event.target instanceof Node && list.current.contains(event.target)) return;
      close();
    };
    const onResize = () => close();
    const onBlur = () => close();
    document.addEventListener('pointerdown', onPointerDown, true);
    document.addEventListener('scroll', onScroll, true);
    window.addEventListener('resize', onResize);
    window.addEventListener('blur', onBlur);
    return () => {
      document.removeEventListener('pointerdown', onPointerDown, true);
      document.removeEventListener('scroll', onScroll, true);
      window.removeEventListener('resize', onResize);
      window.removeEventListener('blur', onBlur);
    };
  }, [open, close]);

  // Keep the highlighted row in view as the keyboard moves it.
  useLayoutEffect(() => {
    if (!open || active < 0) return;
    const row = list.current?.children[active];
    if (row instanceof HTMLElement) row.scrollIntoView({ block: 'nearest' });
  }, [open, active]);

  const step = (from: number, direction: 1 | -1): number => {
    let index = from;
    for (let i = 0; i < options.length; i += 1) {
      index = (index + direction + options.length) % options.length;
      if (!options[index]?.disabled) return index;
    }
    return from;
  };

  // The keyboard in a drop-down list: arrows, Enter, Escape and typing the first
  // letters.
  const onKeyDown = (event: KeyboardEvent<HTMLButtonElement>) => {
    if (disabled) return;
    if (!open) {
      if (event.key === 'ArrowDown' || event.key === 'ArrowUp' || event.key === 'Enter' || event.key === ' ') {
        event.preventDefault();
        show();
      }
      return;
    }
    switch (event.key) {
      case 'ArrowDown':
        event.preventDefault();
        setActive((index) => step(index < 0 ? -1 : index, 1));
        break;
      case 'ArrowUp':
        event.preventDefault();
        setActive((index) => step(index < 0 ? options.length : index, -1));
        break;
      case 'Home':
        event.preventDefault();
        setActive(step(-1, 1));
        break;
      case 'End':
        event.preventDefault();
        setActive(step(options.length, -1));
        break;
      case 'Enter':
      case ' ':
        event.preventDefault();
        pick(active);
        break;
      case 'Escape':
        event.preventDefault();
        close();
        break;
      case 'Tab':
        close();
        break;
      default: {
        // Type-ahead: letters typed within a second accumulate; a repeated
        // single letter cycles through the options starting with it.
        if (event.key.length !== 1 || event.altKey || event.ctrlKey || event.metaKey) return;
        event.preventDefault();
        const now = Date.now();
        const state = typed.current;
        const text = now - state.at < 1000 ? state.text + event.key : event.key;
        typed.current = { text: text.toLowerCase(), at: now };
        const query = typed.current.text;
        const first = query.charAt(0);
        const cycling = query.length > 1 && query.split('').every((c) => c === first);
        const needle = cycling ? first : query;
        const start = active < 0 ? 0 : cycling ? active + 1 : active;
        for (let i = 0; i < options.length; i += 1) {
          const index = (start + i) % options.length;
          const option = options[index];
          if (option && !option.disabled && option.label.toLowerCase().startsWith(needle)) {
            setActive(index);
            break;
          }
        }
      }
    }
  };

  const style: CSSProperties | undefined = placement
    ? {
        top: placement.above ? undefined : placement.top,
        bottom: placement.above ? window.innerHeight - placement.top : undefined,
        left: align === 'end' ? undefined : placement.left,
        right: align === 'end' ? window.innerWidth - placement.left : undefined,
        minWidth: placement.minWidth,
        maxHeight: placement.maxHeight,
      }
    : undefined;

  return (
    <>
      <button
        ref={trigger}
        id={id}
        type="button"
        role="combobox"
        aria-haspopup="listbox"
        aria-expanded={open}
        aria-controls={open ? listId : undefined}
        aria-activedescendant={open && active >= 0 ? `${listId}-${active}` : undefined}
        aria-label={ariaLabel}
        title={title}
        disabled={disabled}
        className={`select select--${variant}${variant === 'field' ? ' field' : ''}${open ? ' select--open' : ''}${
          className ? ` ${className}` : ''
        }`}
        onClick={() => (open ? close() : show())}
        onKeyDown={onKeyDown}
      >
        <span className="select__value">{selected?.label ?? ''}</span>
        <Chevron open={open} />
      </button>
      {open &&
        placement &&
        createPortal(
          <ul
            ref={list}
            id={listId}
            role="listbox"
            aria-label={ariaLabel}
            className={`select__list${placement.above ? ' select__list--above' : ''}`}
            style={style}
            data-no-drag=""
          >
            {options.map((option, index) => (
              <li
                key={option.value}
                id={`${listId}-${index}`}
                role="option"
                aria-selected={option.value === value}
                aria-disabled={option.disabled || undefined}
                className={`select__option${index === active ? ' select__option--active' : ''}${
                  option.value === value ? ' select__option--selected' : ''
                }${option.disabled ? ' select__option--disabled' : ''}`}
                // Keep focus on the trigger: a mousedown on a row would
                // otherwise blur it, and blur is how Tab-away closes the list.
                onPointerDown={(event) => event.preventDefault()}
                onPointerMove={() => {
                  if (!option.disabled && index !== active) setActive(index);
                }}
                onClick={() => pick(index)}
              >
                <span className="select__option-label">{option.label}</span>
                {option.hint && <span className="select__option-hint">{option.hint}</span>}
                {option.value === value && (
                  <svg
                    className="select__check"
                    width="12"
                    height="12"
                    viewBox="0 0 12 12"
                    aria-hidden="true"
                    focusable="false"
                  >
                    <path
                      d="M2.5 6.2 5 8.6l4.5-5"
                      fill="none"
                      stroke="currentColor"
                      strokeWidth="1.6"
                      strokeLinecap="round"
                      strokeLinejoin="round"
                    />
                  </svg>
                )}
              </li>
            ))}
          </ul>,
          document.body,
        )}
    </>
  );
}
