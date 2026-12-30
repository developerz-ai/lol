// The page as `screen.ts` needs it.
import type { ScreenHost } from './screen';
import { themeOf } from './theme';

export const isMac = (platform: string): boolean => /mac|iphone|ipad/i.test(platform);

/** One clock for what this page does later, so that nothing of it outlives its terminal. */
export const later = (fn: () => void, ms: number): (() => void) => {
  const timer = setTimeout(fn, ms);
  return () => clearTimeout(timer);
};

/** After a pause, as in a tab that was not seen, it goes on as after a slow frame. */
const LONGEST_FRAME_MS = 100;

/** For a scroll that runs out by itself, and not at all for who wants less motion. */
const frames = (tick: (ms: number) => void): (() => void) => {
  if (matchMedia('(prefers-reduced-motion: reduce)').matches) return () => undefined;
  let last: number | undefined;
  let next = 0;
  const book = (): void => {
    // why: it ends within seconds, and the kit's loop is 3 kB on every device for what never does.
    next = requestAnimationFrame((at) => {
      book(); // before the tick, which may call it off
      const ms = at - (last ?? at);
      last = at;
      tick(Math.min(ms, LONGEST_FRAME_MS));
    });
  };
  book();
  return () => cancelAnimationFrame(next);
};

export const browserHost = (
  el: HTMLElement,
  /** Of whoever shows it. */
  acts: Pick<ScreenHost, 'copy' | 'visit' | 'paths'>,
): ScreenHost => {
  const style = getComputedStyle(el);
  return {
    page: document,
    mac: isMac(navigator.platform),
    hand: matchMedia('(pointer: coarse)').matches,
    theme: () => themeOf((name) => style.getPropertyValue(`--color-${name}`)),
    font: style.getPropertyValue('--font-mono').trim() || 'monospace',
    ...acts,
    later,
    now: () => performance.now(),
    frames,
  };
};

/** Calls `fn` when the page turns light or dark, by its switch or with the system. */
export const onTheme = (fn: () => void): (() => void) => {
  const watcher = new MutationObserver(fn);
  watcher.observe(document.documentElement, { attributeFilter: ['data-theme', 'class', 'style'] });
  const system = matchMedia('(prefers-color-scheme: dark)');
  system.addEventListener('change', fn);
  return () => {
    watcher.disconnect();
    system.removeEventListener('change', fn);
  };
};

/** Calls `fn` when somebody comes back to this page from another tab, window or device. */
export const onReturn = (fn: () => void): (() => void) => {
  const seen = (): void => {
    if (document.visibilityState === 'visible') fn();
  };
  document.addEventListener('visibilitychange', seen);
  addEventListener('focus', seen);
  return () => {
    document.removeEventListener('visibilitychange', seen);
    removeEventListener('focus', seen);
  };
};

/**
 * Calls `fn` when a person is at `el`: a key, a finger, the mouse. What a terminal sends is no sign
 * of one, it also answers what programs ask it.
 */
export const onHand = (el: EventTarget, fn: () => void): (() => void) => {
  // On the way down: xterm keeps its keys to itself.
  const settings = { capture: true, passive: true };
  el.addEventListener('keydown', fn, settings);
  el.addEventListener('pointerdown', fn, settings);
  return () => {
    el.removeEventListener('keydown', fn, settings);
    el.removeEventListener('pointerdown', fn, settings);
  };
};
