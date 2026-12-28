// A mouse, a finger or two on a surface, as two things: it is moved, and it is made larger around a
// spot. Shared by the viewers whose surface does not scroll.
import type { Spot } from './place';

export interface Hands {
  move(by: Spot): void;
  /** `at`: from the middle of the surface. */
  zoom(by: number, at: Spot): void;
  /** Pressed and let go in the same place. */
  press(at: Spot): void;
}

/** A finger is never quite still. */
const STILL = 5;
/** Of one notch of a wheel; a touchpad sends many small ones. */
const WHEEL = 0.0018;
const PINCH = 0.01;
/** Some browsers count a wheel in lines. */
const LINE = 16;

const middle = (spots: readonly Spot[]): Spot => ({
  x: spots.reduce((sum, { x }) => sum + x, 0) / spots.length,
  y: spots.reduce((sum, { y }) => sum + y, 0) / spots.length,
});

const apart = ([a, b]: readonly Spot[]): number =>
  a === undefined || b === undefined ? 0 : Math.hypot(a.x - b.x, a.y - b.y);

/** Listens until `signal` ends. */
export const takeHands = (surface: HTMLElement, hands: Hands, signal: AbortSignal): void => {
  const down = new Map<number, Spot>();
  let way = 0;
  const from = (event: MouseEvent): Spot => {
    const { left, top, width, height } = surface.getBoundingClientRect();
    return { x: event.clientX - left - width / 2, y: event.clientY - top - height / 2 };
  };
  const options = { signal };
  surface.addEventListener(
    'wheel',
    (event) => {
      event.preventDefault();
      const delta = event.deltaY * (event.deltaMode === 1 ? LINE : 1);
      hands.zoom(Math.exp(-delta * (event.ctrlKey ? PINCH : WHEEL)), from(event));
    },
    { signal, passive: false },
  );
  surface.addEventListener(
    'pointerdown',
    (event) => {
      if (event.button !== 0) return;
      surface.setPointerCapture(event.pointerId);
      if (down.size === 0) way = 0;
      down.set(event.pointerId, from(event));
    },
    options,
  );
  surface.addEventListener(
    'pointermove',
    (event) => {
      if (!down.has(event.pointerId)) return;
      const before = [...down.values()];
      down.set(event.pointerId, from(event));
      const now = [...down.values()];
      const [was, is] = [middle(before), middle(now)];
      way += Math.hypot(is.x - was.x, is.y - was.y);
      if (way < STILL && now.length === 1) return;
      hands.move({ x: is.x - was.x, y: is.y - was.y });
      if (now.length === 2 && apart(before) > 0) hands.zoom(apart(now) / apart(before), is);
    },
    options,
  );
  const up = (event: PointerEvent): void => {
    const at = down.get(event.pointerId);
    down.delete(event.pointerId);
    if (at !== undefined && event.type === 'pointerup' && down.size === 0 && way < STILL) {
      hands.press(at);
    }
    // The finger that stays does not press in the end.
    if (down.size > 0) way = STILL;
  };
  surface.addEventListener('pointerup', up, options);
  surface.addEventListener('pointercancel', up, options);
};
