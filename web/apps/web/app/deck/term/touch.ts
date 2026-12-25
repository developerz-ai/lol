// Fingers on a terminal. xterm draws the text itself, so the browser neither scrolls nor selects
// it: one finger scrolls and lets go with a swing, held still it selects, two change the size.

export interface Finger {
  readonly x: number;
  readonly y: number;
}

export interface TouchActions {
  /** Whole and part lines are the caller's business; down is positive. */
  scroll(pixels: number): void;
  /** Pixels a millisecond at the moment the finger left. */
  swing(speed: number): void;
  /** Anything that is still swinging stops. */
  still(): void;
  /** Held at one place. */
  hold(at: Finger): void;
  /** Moved on after `hold`. */
  extend(to: Finger): void;
  /** Left after `hold`. */
  held(): void;
  /** Two fingers: how far they are apart, as a share of the distance they started with. */
  pinch(scale: number): void;
  pinched(): void;
}

export interface Touching {
  start(fingers: readonly Finger[], at: number): void;
  /** `true`: the gesture is the terminal's, the browser gets nothing of it. */
  move(fingers: readonly Finger[], at: number): boolean;
  /** As `move`: a tap is left to the browser. */
  end(left: number, at: number): boolean;
  cancel(): void;
}

const HOLD_MS = 450;
/** A finger that means to stay still moves this much. */
const SLACK = 8;
/** Only the last moments before it leaves say how fast it was. */
const RECENT_MS = 80;
const SLOWEST = 0.15;

type Gesture = 'none' | 'maybe' | 'scroll' | 'hold' | 'pinch';

const apart = ([a, b]: readonly Finger[]): number =>
  a === undefined || b === undefined ? 0 : Math.hypot(a.x - b.x, a.y - b.y);

export const touching = (
  actions: TouchActions,
  later: (fn: () => void, ms: number) => () => void,
): Touching => {
  let gesture: Gesture = 'none';
  let first: Finger = { x: 0, y: 0 };
  let y = 0;
  let distance = 0;
  let trail: { readonly y: number; readonly at: number }[] = [];
  let unhold = (): void => {};

  const finish = (): void => {
    unhold();
    if (gesture === 'hold') actions.held();
    if (gesture === 'pinch') actions.pinched();
    gesture = 'none';
  };

  return {
    start(fingers, at) {
      actions.still();
      const [one] = fingers;
      if (one === undefined) return;
      if (fingers.length > 1) {
        if (gesture === 'hold') return;
        unhold();
        gesture = 'pinch';
        distance = apart(fingers);
        return;
      }
      gesture = 'maybe';
      first = one;
      y = one.y;
      trail = [{ y, at }];
      unhold = later(() => {
        gesture = 'hold';
        actions.hold(first);
      }, HOLD_MS);
    },
    move(fingers, at) {
      const [one] = fingers;
      if (one === undefined || gesture === 'none') return false;
      if (gesture === 'pinch') {
        if (fingers.length > 1 && distance > 0) actions.pinch(apart(fingers) / distance);
        return true;
      }
      if (gesture === 'hold') {
        actions.extend(one);
        return true;
      }
      if (gesture === 'maybe') {
        if (Math.hypot(one.x - first.x, one.y - first.y) < SLACK) return true;
        unhold();
        gesture = 'scroll';
        y = one.y;
      }
      actions.scroll(y - one.y);
      y = one.y;
      trail = [...trail.filter((point) => at - point.at <= RECENT_MS), { y, at }];
      return true;
    },
    end(left, at) {
      if (left > 0 && gesture === 'pinch') return true;
      const was = gesture;
      finish();
      if (was === 'scroll') {
        const from = trail.find((point) => at - point.at <= RECENT_MS);
        const speed = from === undefined || at <= from.at ? 0 : (from.y - y) / (at - from.at);
        if (Math.abs(speed) > SLOWEST) actions.swing(speed);
      }
      return was !== 'maybe' && was !== 'none';
    },
    cancel: finish,
  };
};

/** How a swing runs down: each millisecond it keeps this share of its speed. */
const KEEPS = 0.9975;

/** One step of a swing: the pixels it moved and the speed it has left, `0` when it is over. */
export const swung = (
  speed: number,
  ms: number,
): { readonly pixels: number; readonly speed: number } => {
  const left = speed * KEEPS ** ms;
  return { pixels: ((speed + left) / 2) * ms, speed: Math.abs(left) < 0.02 ? 0 : left };
};
