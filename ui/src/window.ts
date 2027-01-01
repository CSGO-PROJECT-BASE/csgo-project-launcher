import { bridge } from './bridge/bridge';
import type { CommandName, ResizeEdge } from './bridge/types';

/**
 * Window chrome.
 *
 * The launcher's window has no native title bar (same custom frame the GDI
 * client uses), and the WebView2 control is a child window that swallows the
 * mouse — so the page cannot drag or close the window on its own the way a
 * browser tab could. Each control is therefore a real native call: React asks,
 * C++ acts on the HWND. There is no web-side simulation of any of this.
 *
 * Outside the launcher (`npm run dev` in a browser) the bridge is unavailable
 * and every call rejects. That is the correct outcome — there is no window to
 * control — so the rejection is logged rather than surfaced as an error the
 * player would not understand.
 */
function send(command: CommandName): void {
  void bridge.invoke(command).catch((error: unknown) => {
    console.warn(`[window] ${command} failed:`, error);
  });
}

/**
 * Whether a pointerdown landed on something the player can operate.
 *
 * Anything clickable keeps its click; everything else in a drag region is
 * grab-to-move. Checked against the event TARGET rather than by geometry, so a
 * control added to a drag region later is excluded automatically instead of
 * needing a matching hole punched in a hit-test rectangle.
 *
 * Lives here rather than in Header.tsx because the sign-in screen is a drag
 * region too and needs the identical rule -- and "identical" is the whole
 * point: two copies of this predicate would drift, and the drift would show up
 * as one screen where a particular control drags the window.
 */
export function isInteractive(target: EventTarget | null): boolean {
  return (
    target instanceof Element &&
    target.closest(
      'button, a, input, select, textarea, label, [role="tab"], [role="button"], [data-no-drag]',
    ) !== null
  );
}

/**
 * Marks an element as a title-bar drag handle.
 *
 * Spread onto the element: `<div {...dragRegion()}>`. Left button only (a
 * right-click is a context menu, and starting a move loop on it strands the
 * mouse), and only when the press did not land on a control.
 *
 * Note there is no `-webkit-app-region: drag` anywhere in this app. That is an
 * Electron extension; WebView2 does not implement it, and a CSS rule that
 * silently does nothing is worse than no rule at all. The drag is a real
 * native call.
 */
export function dragRegion(): {
  onPointerDown: (event: { button: number; target: EventTarget | null }) => void;
} {
  return {
    onPointerDown: (event) => {
      if (event.button !== 0 || isInteractive(event.target)) return;
      windowControls.beginDrag();
    },
  };
}

export const windowControls = {
  /**
   * Hands the drag to the native move loop; ends when the mouse is released.
   * Two of these close together in time and space are treated natively as a
   * title-bar double-click and maximise instead — the page cannot detect that
   * itself, because the first press takes the mouse away from it.
   */
  beginDrag: () => send('window/drag'),
  beginResize: (edge: ResizeEdge) => {
    void bridge.invoke('window/resize', { edge }).catch((error: unknown) => {
      console.warn('[window] window/resize failed:', error);
    });
  },
  minimize: () => send('window/minimize'),
  toggleMaximize: () => send('window/toggle-maximize'),
  close: () => send('window/close'),
  /** Really quits, even with "keep running in the tray" on. */
  quit: () => send('window/quit'),
};

const RESIZE_EDGES: readonly ResizeEdge[] = [
  'top',
  'bottom',
  'left',
  'right',
  'top-left',
  'top-right',
  'bottom-left',
  'bottom-right',
];

/**
 * Invisible strips along the window's edges and corners that resize it.
 *
 * Since 2 Nov 2026 the page fills the whole window. It used to sit 8px in, so
 * the native frame could be grabbed in the gap, but that gap showed as a dark
 * band with its own corner between the window's rounded edge and the page's.
 * Now the page catches the press itself and hands it to the native sizing
 * loop, the same way the header hands over a drag. Hidden while maximised
 * (global.css), because a maximised window cannot be resized from its edges.
 */
function addResizeEdges(): void {
  if (document.querySelector('.window-edge')) return;
  for (const edge of RESIZE_EDGES) {
    const strip = document.createElement('div');
    strip.className = `window-edge window-edge--${edge}`;
    strip.setAttribute('aria-hidden', 'true');
    strip.addEventListener('pointerdown', (event) => {
      if (event.button !== 0) return;
      event.preventDefault();
      event.stopPropagation();
      windowControls.beginResize(edge);
    });
    document.body.appendChild(strip);
  }
}

/**
 * Keeps a class on <html> saying whether the window is maximised, so the
 * rounded corners and the resize edges (global.css) are only there when the
 * window itself is a normal, rounded window.
 *
 * Sizes give a quick first guess on every resize, then the launcher is asked
 * for the real answer (window/state). The guess alone used to go wrong when
 * coming back from full screen to a window, leaving the page square inside a
 * rounded window. Asking also catches Win+Up, double-clicking the header and
 * dragging to the top of the screen.
 */
export function followMaximisedState(): void {
  const root = document.documentElement;
  let asked = 0;
  const update = () => {
    const fillsScreen =
      Math.abs(window.innerWidth - window.screen.availWidth) <= 2 &&
      Math.abs(window.innerHeight - window.screen.availHeight) <= 2;
    root.classList.toggle('window--maximised', fillsScreen);
    const ask = ++asked;
    void bridge
      .invoke('window/state')
      .then((state) => {
        // Only the newest answer counts; resizes come in bursts.
        if (ask === asked) root.classList.toggle('window--maximised', state.maximized);
      })
      .catch(() => {
        // Outside the launcher (npm run dev) there is no window to ask about;
        // the size guess stands.
      });
  };
  addResizeEdges();
  update();
  window.addEventListener('resize', update);
}
