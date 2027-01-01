import { useEffect, useState } from 'react';
import './Background.css';

/**
 * Whether the launcher is the window the player is using right now.
 *
 * False while another window has focus -- the game, above all. The launcher
 * is usually still open behind the game rather than minimised, and a window
 * that is merely covered is still drawn: the drift below kept the graphics
 * card producing a fresh frame of the launcher sixty times a second, all game
 * long, for a background nobody could see.
 */
function useWindowInUse(): boolean {
  const [inUse, setInUse] = useState(
    () => document.visibilityState === 'visible' && document.hasFocus(),
  );
  useEffect(() => {
    const update = () => {
      const now = document.visibilityState === 'visible' && document.hasFocus();
      setInUse(now);
      // 22 Oct 2026: on the root too, so every other endlessly looping
      // decoration (the sidebar pulse, the queue dot, the clip bar) can hold
      // still the same way -- see the end of Background.css.
      document.documentElement.dataset.inUse = now ? '1' : '0';
    };
    window.addEventListener('focus', update);
    window.addEventListener('blur', update);
    document.addEventListener('visibilitychange', update);
    update();
    return () => {
      window.removeEventListener('focus', update);
      window.removeEventListener('blur', update);
      document.removeEventListener('visibilitychange', update);
    };
  }, []);
  return inUse;
}

/**
 * The animated backdrop.
 *
 * MOUNTED ONCE, at the very top of App.tsx — above the sign-in / shell branch,
 * not inside AppShell. That placement is the whole feature. A background
 * mounted per page restarts its animation on every navigation, which is what
 * the old one did: the drift visibly snapped back to frame zero each time you
 * clicked a nav row, and the cost of building it was paid on every click. Here
 * the element is created once for the lifetime of the WebView and React never
 * unmounts it, so the motion is continuous across every page change and across
 * sign-in.
 *
 * COST. Three layers, and nothing per frame from JavaScript — there is no
 * requestAnimationFrame anywhere in this file, because CSS keyframes run on the
 * compositor thread and a JS-driven background competes with the UI for the
 * main thread precisely when the UI is busiest (page switch, inventory load).
 *
 * Each layer animates `transform` ONLY. No width/height/top/left (layout), no
 * background-position (paint), no filter: blur() — a blur on a full-window
 * layer is re-rasterised whenever anything beneath it changes, and it is the
 * single most expensive thing you can put behind a UI. The softness comes from
 * radial-gradient colour stops instead, which are rasterised once into the
 * layer's texture and then merely moved.
 *
 * `will-change: transform` promotes each layer to its own compositor layer up
 * front, so the drift never triggers a repaint of the page above it. Three is
 * a deliberate ceiling: layers are GPU memory, and at 1080p three full-window
 * textures is about 25MB, which is the most a background may spend.
 *
 * REDUCED MOTION. `prefers-reduced-motion: reduce` stops the animation dead
 * (see Background.css) and leaves the gradients in place, so the look survives
 * and only the movement goes. WebView2 honours the Windows "Show animations"
 * setting for this query, so this is a real preference and not a theoretical
 * one.
 *
 * Inert to the mouse: `pointer-events: none`, and it sits at a negative
 * z-index beneath everything, so it can never intercept a click or a
 * title-bar drag.
 */
export function Background() {
  // Paused, not reset: the layers hold their place while the launcher is not
  // in use and carry on from there when it is. At a few pixels a minute the
  // pause itself cannot be seen.
  const inUse = useWindowInUse();
  return (
    <div className={inUse ? 'bg' : 'bg bg--still'} aria-hidden="true">
      <span className="bg__layer bg__layer--one" />
      <span className="bg__layer bg__layer--two" />
      <span className="bg__layer bg__layer--three" />
    </div>
  );
}
