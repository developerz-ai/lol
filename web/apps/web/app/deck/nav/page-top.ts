// All pages scroll in one box, which knows nothing of them: a new one would begin where the last one
// was left. So where each stood is kept here, and given back when one comes back to it.

/** As of a list that is still coming: so long it is waited for, then one reads where one is. */
const LATE_MS = 2000;
const STEP_MS = 50;

type Box = Pick<HTMLElement, 'scrollTop' | 'addEventListener' | 'removeEventListener'>;

export interface PageTop {
  /** `visit`: of `Nav`. `undefined`: a page that sees to it itself, or nobody comes back to. */
  show(visit: string | undefined): void;
  stop(): void;
}

export const createPageTop = (
  box: Box,
  later: (fn: () => void, ms: number) => () => void,
): PageTop => {
  const kept = new Map<string, number>();
  let here: string | undefined;
  /** How far it got on the way to where one was; `null`: it is there. */
  let reached: number | null = null;
  let callOff = (): void => {};

  const keep = (): void => {
    // Who scrolls meanwhile has gone on.
    if (reached !== null && box.scrollTop === reached) return;
    reached = null;
    callOff();
    if (here !== undefined) kept.set(here, box.scrollTop);
  };
  const reach = (top: number, left: number): void => {
    if (reached !== null && box.scrollTop !== reached) return;
    box.scrollTop = top;
    reached = Math.abs(box.scrollTop - top) < 1 || left <= 0 ? null : box.scrollTop;
    if (reached !== null) callOff = later(() => reach(top, left - STEP_MS), STEP_MS);
  };
  box.addEventListener('scroll', keep, { passive: true });
  return {
    show(visit) {
      callOff();
      here = visit;
      reached = null;
      reach((visit === undefined ? undefined : kept.get(visit)) ?? 0, LATE_MS);
    },
    stop() {
      callOff();
      box.removeEventListener('scroll', keep);
    },
  };
};
