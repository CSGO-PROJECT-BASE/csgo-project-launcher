import { useEffect } from 'react';

/*
 * Page-wide motion that needs a little script (15 Nov 2026, the redesign).
 *
 * useTabGlide: every row of tabs on a page gets one underline that slides
 * across to the tab you pick, and what the tab shows fades in, instead of the
 * page just swapping. It works on every ".tabs" row without touching the
 * pages: it watches the page column, adds the sliding line to each row it
 * finds and moves it whenever the current tab changes.
 *
 * useAwayFlag: marks the launcher as "away" while it is minimised or another
 * window is in front, so the slow ambient effects (drifting map pictures, the
 * main button's glow, pulsing dots) stop using the PC when nobody is looking.
 */

function reducedMotion(): boolean {
  return typeof window !== 'undefined' && window.matchMedia?.('(prefers-reduced-motion: reduce)').matches === true;
}

const FADE: Keyframe[] = [
  { opacity: 0, transform: 'translateY(4px)' },
  { opacity: 1, transform: 'none' },
];

/** What a tab row shows: what follows it in its own box, then the page's next sections. */
function fadeContentAfter(tabs: Element, root: HTMLElement): void {
  const targets: Element[] = [];
  for (let next = tabs.nextElementSibling; next; next = next.nextElementSibling) targets.push(next);
  let section: Element | null = tabs;
  while (section && section.parentElement !== root) section = section.parentElement;
  if (section && section !== tabs) {
    for (let next = section.nextElementSibling; next; next = next.nextElementSibling) targets.push(next);
  }
  targets.slice(0, 6).forEach((element) => {
    // No fill: nothing is left on the element once it has played, so a panel
    // never keeps a transform (that would trap the popups inside it).
    element.animate(FADE, { duration: 220, easing: 'cubic-bezier(0.2, 0.8, 0.2, 1)' });
  });
}

// Moves the line under the tabs to the tab you picked.
export function useTabGlide(root: { current: HTMLElement | null }, key: string, enabled: boolean): void {
  useEffect(() => {
    const element = root.current;
    if (!element || !enabled || typeof MutationObserver === 'undefined') return;
    const still = reducedMotion();
    const lastCurrent = new WeakMap<Element, Element | null>();
    let queued = 0;

    const place = () => {
      queued = 0;
      element.querySelectorAll('.tabs').forEach((tabs) => {
        if (!(tabs instanceof HTMLElement)) return;
        const current = tabs.querySelector<HTMLElement>(':scope > .tab--current, :scope > * > .tab--current');
        let glide = tabs.querySelector<HTMLElement>(':scope > .tabs__glide');
        if (!glide) {
          glide = document.createElement('span');
          glide.className = 'tabs__glide';
          glide.setAttribute('aria-hidden', 'true');
          tabs.classList.add('tabs--glide');
          tabs.appendChild(glide);
        }
        if (!current) {
          glide.style.opacity = '0';
        } else {
          const box = tabs.getBoundingClientRect();
          const tab = current.getBoundingClientRect();
          const inset = 12;
          glide.style.opacity = '1';
          glide.style.left = '0';
          glide.style.top = `${tab.bottom - box.top + tabs.scrollTop - 2}px`;
          glide.style.width = `${Math.max(0, tab.width - inset * 2)}px`;
          glide.style.transform = `translateX(${tab.left - box.left + tabs.scrollLeft + inset}px)`;
        }
        const before = lastCurrent.get(tabs);
        if (before !== undefined && before !== current && current && !still) fadeContentAfter(tabs, element);
        lastCurrent.set(tabs, current);
      });
    };

    place();
    const queue = () => {
      if (queued === 0) queued = window.requestAnimationFrame(place);
    };
    const watch = new MutationObserver(queue);
    watch.observe(element, { childList: true, subtree: true, attributes: true, attributeFilter: ['class'] });
    window.addEventListener('resize', queue);
    return () => {
      watch.disconnect();
      window.removeEventListener('resize', queue);
      if (queued !== 0) window.cancelAnimationFrame(queued);
    };
  }, [root, key, enabled]);
}

export function useAwayFlag(): void {
  useEffect(() => {
    const html = document.documentElement;
    const update = () => {
      const away = document.visibilityState === 'hidden' || !document.hasFocus();
      html.classList.toggle('cs-away', away);
    };
    update();
    window.addEventListener('focus', update);
    window.addEventListener('blur', update);
    document.addEventListener('visibilitychange', update);
    return () => {
      window.removeEventListener('focus', update);
      window.removeEventListener('blur', update);
      document.removeEventListener('visibilitychange', update);
      html.classList.remove('cs-away');
    };
  }, []);
}
