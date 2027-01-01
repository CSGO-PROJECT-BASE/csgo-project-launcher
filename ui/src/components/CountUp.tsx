import { useEffect, useRef, useState } from 'react';

/*
 * A figure that counts up to its value (15 Nov 2026, the redesign's motion).
 *
 * Takes the text exactly as the page would print it ("20.0", "£1,345.21",
 * "Placements 6/10", "19 days 4 hours") and animates the FIRST number in it,
 * keeping everything around it, its decimals and its thousands commas. When
 * the value changes it counts from the old figure to the new one. Reduced
 * motion, or text with no number, shows the text as it is.
 */

const NUMBER = /-?\d[\d,]*(?:\.\d+)?/;

function format(value: number, decimals: number, commas: boolean): string {
  const fixed = value.toFixed(decimals);
  if (!commas) return fixed;
  const [whole, part] = fixed.split('.');
  return (whole ?? '').replace(/\B(?=(\d{3})+(?!\d))/g, ',') + (part !== undefined ? `.${part}` : '');
}

function reducedMotion(): boolean {
  return typeof window !== 'undefined' && window.matchMedia?.('(prefers-reduced-motion: reduce)').matches === true;
}

function startText(text: string): string {
  const match = NUMBER.exec(text);
  if (!match || reducedMotion()) return text;
  const raw = match[0];
  const decimals = (raw.split('.')[1] ?? '').length;
  return text.slice(0, match.index) + format(0, decimals, false) + text.slice(match.index + raw.length);
}

// A number that counts up to its value.
export function CountUp({ text, duration = 1200 }: { text: string; duration?: number }) {
  const [shown, setShown] = useState(() => startText(text));
  const from = useRef(0);

  useEffect(() => {
    const match = NUMBER.exec(text);
    if (!match || reducedMotion()) {
      setShown(text);
      return;
    }
    const raw = match[0];
    const target = parseFloat(raw.replace(/,/g, ''));
    if (!Number.isFinite(target)) {
      setShown(text);
      return;
    }
    const decimals = (raw.split('.')[1] ?? '').length;
    const commas = raw.includes(',');
    const before = text.slice(0, match.index);
    const after = text.slice(match.index + raw.length);
    const start = from.current;
    let frame = 0;
    let began = 0;
    const step = (now: number) => {
      if (began === 0) began = now;
      const progress = Math.min(1, (now - began) / duration);
      const eased = 1 - Math.pow(1 - progress, 3);
      setShown(before + format(start + (target - start) * eased, decimals, commas) + after);
      if (progress < 1) frame = window.requestAnimationFrame(step);
      else from.current = target;
    };
    frame = window.requestAnimationFrame(step);
    return () => {
      window.cancelAnimationFrame(frame);
      from.current = target;
    };
  }, [text, duration]);

  return <>{shown}</>;
}

/*
 * Every page's headline figures count up too (15 Nov 2026), without touching
 * each page: AppShell watches the page column, and the first time one of the
 * figures listed here appears it counts it up from nought. Only a figure that
 * is one plain run of text is animated, and if the page changes the figure
 * while it is counting, the page wins and the counting stops at once. Home's
 * own figures use <CountUp> and are left out here.
 */
const PAGE_FIGURES = [
  '.metric__value:not(.hero__ratings .metric__value)',
  '.crating__value',
  '.lobbypop__value',
  '.stats-strip__value',
  '.stats__hero',
  '.referral__value',
  '.skillcard__score strong',
  '.pass__lap-number',
  '.rewards__games-count',
  '.statspage__rating-value',
  '.statspage__tile-value',
  '.cup-hero__amount',
  '.shop__balance',
  '.team-stat__value',
  '.missions__count',
].join(', ');

// Counts up the number inside one element.
function countElement(element: Element): void {
  if (element.hasAttribute('data-cs-counted')) return;
  element.setAttribute('data-cs-counted', '');
  const node = element.firstChild;
  if (element.childNodes.length !== 1 || !node || node.nodeType !== Node.TEXT_NODE) return;
  const text = node.nodeValue ?? '';
  const match = NUMBER.exec(text);
  if (!match) return;
  const raw = match[0];
  const target = parseFloat(raw.replace(/,/g, ''));
  if (!Number.isFinite(target) || target === 0) return;
  const decimals = (raw.split('.')[1] ?? '').length;
  const commas = raw.includes(',');
  const before = text.slice(0, match.index);
  const after = text.slice(match.index + raw.length);
  let written: string | null = null;
  let began = 0;
  const step = (now: number) => {
    // The page has put something else there: leave it alone.
    if (written !== null && node.nodeValue !== written) return;
    if (began === 0) began = now;
    const progress = Math.min(1, (now - began) / 1100);
    const eased = 1 - Math.pow(1 - progress, 3);
    written = progress < 1 ? before + format(target * eased, decimals, commas) + after : text;
    node.nodeValue = written;
    if (progress < 1) window.requestAnimationFrame(step);
  };
  window.requestAnimationFrame(step);
}

// Counts up every number inside a part of the page.
export function useCountUpWithin(root: { current: HTMLElement | null }, key: string, enabled = true): void {
  useEffect(() => {
    const element = root.current;
    if (!element || !enabled || reducedMotion() || typeof MutationObserver === 'undefined') return;
    let queued = 0;
    const run = () => {
      queued = 0;
      element.querySelectorAll(PAGE_FIGURES).forEach(countElement);
    };
    run();
    const watch = new MutationObserver(() => {
      if (queued === 0) queued = window.requestAnimationFrame(run);
    });
    watch.observe(element, { childList: true, subtree: true });
    return () => {
      watch.disconnect();
      if (queued !== 0) window.cancelAnimationFrame(queued);
    };
  }, [root, key, enabled]);
}
