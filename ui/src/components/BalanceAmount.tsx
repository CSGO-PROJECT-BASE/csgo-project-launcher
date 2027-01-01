import { useEffect, useRef, useState } from 'react';

/*
 * The balance in the header (15 Nov 2026, the redesign). When it changes it
 * counts from the old amount to the new one and flashes green when money came
 * in (a drop, a sale, a prize) or red when it went out. The first amount after
 * start-up just appears, and so does a change of currency.
 *
 * Only an amount written the usual way (commas between thousands, a dot before
 * the pence) is counted; any other format just flashes, so nothing is ever
 * shown wrongly mid-count.
 */

const AMOUNT = /^(\D*?)(-?\d{1,3}(?:,\d{3})*(?:\.\d+)?)(\D*)$/;

interface Parsed {
  before: string;
  after: string;
  value: number;
  decimals: number;
}

function parse(text: string): Parsed | null {
  const match = AMOUNT.exec(text.trim());
  if (!match) return null;
  const raw = match[2] ?? '';
  const value = parseFloat(raw.replace(/,/g, ''));
  if (!Number.isFinite(value)) return null;
  return { before: match[1] ?? '', after: match[3] ?? '', value, decimals: (raw.split('.')[1] ?? '').length };
}

function money(value: number, decimals: number): string {
  const [whole, part] = value.toFixed(decimals).split('.');
  return (whole ?? '').replace(/\B(?=(\d{3})+(?!\d))/g, ',') + (part !== undefined ? `.${part}` : '');
}

function reducedMotion(): boolean {
  return typeof window !== 'undefined' && window.matchMedia?.('(prefers-reduced-motion: reduce)').matches === true;
}

// Shows a balance and counts up when it changed.
export function BalanceAmount({ text }: { text: string }) {
  const [shown, setShown] = useState(text);
  const [flash, setFlash] = useState<{ way: 'up' | 'down'; n: number } | null>(null);
  const previous = useRef<string | null>(null);

  useEffect(() => {
    const old = previous.current;
    previous.current = text;
    if (old === null || old === text) {
      setShown(text);
      return;
    }
    const from = parse(old);
    const to = parse(text);
    // A different currency or format is not a change of balance.
    if (!from || !to || from.before !== to.before || from.after !== to.after || from.value === to.value) {
      setShown(text);
      return;
    }
    setFlash((last) => ({ way: to.value > from.value ? 'up' : 'down', n: (last?.n ?? 0) + 1 }));
    if (reducedMotion()) {
      setShown(text);
      return;
    }
    let frame = 0;
    let began = 0;
    const step = (now: number) => {
      if (began === 0) began = now;
      const progress = Math.min(1, (now - began) / 900);
      const eased = 1 - Math.pow(1 - progress, 3);
      setShown(
        progress < 1 ? to.before + money(from.value + (to.value - from.value) * eased, to.decimals) + to.after : text,
      );
      if (progress < 1) frame = window.requestAnimationFrame(step);
    };
    frame = window.requestAnimationFrame(step);
    return () => {
      window.cancelAnimationFrame(frame);
      setShown(text);
    };
  }, [text]);

  return (
    <span
      // A new key per change restarts the flash even when two land close together.
      key={flash?.n ?? 0}
      className={`pill__amount${flash ? ` pill__amount--${flash.way}` : ''}`}
    >
      {shown}
    </span>
  );
}
