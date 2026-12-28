// The zoom of what is scrolled, pages of a PDF or of a Word file: as wide as the window at first, and
// again when the window changes, until somebody has set another one.
import type { Zoom } from './viewer';

const STEP = 1.25;
/** Of a touchpad, or a wheel with Ctrl. */
const WHEEL = 0.01;

export interface ScaleInput {
  readonly scroller: HTMLElement;
  readonly least: number;
  readonly most: number;
  /** The zoom at which all of its width is in sight. */
  readonly fitting: () => number;
  /** Draws it at this zoom. What is in the middle stays there. */
  readonly set: (zoom: number) => void;
  readonly changed: () => void;
  readonly percent: (share: number) => string;
}

export interface Scale {
  readonly zoom: Zoom;
  now(): number;
  stop(): void;
}

const apart = ([a, b]: readonly Touch[]): number =>
  a === undefined || b === undefined ? 0 : Math.hypot(a.clientX - b.clientX, a.clientY - b.clientY);

export const scaleOf = (input: ScaleInput): Scale => {
  const { scroller, least, most } = input;
  let now = 1;
  let isFitted = true;
  const to = (next: number): void => {
    const before = now;
    now = Math.min(most, Math.max(least, next));
    const [x, y] = [scroller.clientWidth / 2, scroller.clientHeight / 2];
    const [left, top] = [scroller.scrollLeft + x, scroller.scrollTop + y];
    input.set(now);
    const grown = now / before;
    scroller.scrollLeft = left * grown - x;
    // From its top it grows downwards: the first line stays in sight.
    if (top > y) scroller.scrollTop = top * grown - y;
    input.changed();
  };
  const fit = (): void => {
    isFitted = true;
    to(input.fitting());
  };
  const by = (factor: number): void => {
    isFitted = false;
    to(now * factor);
  };
  const closed = new AbortController();
  const { signal } = closed;
  scroller.addEventListener(
    'wheel',
    (event) => {
      if (!event.ctrlKey) return;
      event.preventDefault();
      by(Math.exp(-event.deltaY * WHEEL));
    },
    { passive: false, signal },
  );
  let fingers = 0;
  scroller.addEventListener(
    'touchmove',
    (event) => {
      const wide = apart([...event.touches]);
      if (wide === 0) return;
      // Else the browser makes the whole page larger.
      event.preventDefault();
      if (fingers > 0) by(wide / fingers);
      fingers = wide;
    },
    { passive: false, signal },
  );
  scroller.addEventListener(
    'touchend',
    () => {
      fingers = 0;
    },
    { signal },
  );
  const watch = new ResizeObserver(() => {
    if (isFitted) fit();
  });
  watch.observe(scroller);
  fit();
  return {
    zoom: {
      larger: () => by(STEP),
      smaller: () => by(1 / STEP),
      fit,
      value: () => input.percent(now),
    },
    now: () => now,
    stop: () => {
      closed.abort();
      watch.disconnect();
    },
  };
};
