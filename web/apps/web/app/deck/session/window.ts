// Which blocks of a long transcript are in the document, and where the reader is in it. Numbers
// only; `transcript-view.tsx` measures and scrolls. Every block that is drawn is drawn whole, so
// no height is ever guessed and nothing jumps when it is measured.

/** Blocks drawn, counted from the end: a page put before the rest changes neither number. */
export interface Window {
  readonly top: number;
  readonly bottom: number;
}

/** Blocks that come and go at an edge at once, and the most that are drawn. */
export const STEP = 40;
export const MOST = 240;

export const FIRST: Window = { top: STEP, bottom: 0 };

export const rangeOf = (
  { top, bottom }: Window,
  length: number,
): { readonly start: number; readonly end: number } => ({
  start: Math.max(0, length - top),
  end: Math.max(0, length - bottom),
});

/** The reader nears the first block drawn: more before it, fewer at the far end. */
export const up = ({ top, bottom }: Window, length: number): Window => {
  const next = Math.min(length, top + STEP);
  return { top: next, bottom: Math.max(bottom, next - MOST) };
};

export const down = ({ top, bottom }: Window): Window => {
  const next = Math.max(0, bottom - STEP);
  return { top: Math.min(top, next + MOST), bottom: next };
};

/** `added` blocks came at the end. `held`: the reader is at the end and stays there. */
export const grown = ({ top, bottom }: Window, added: number, held: boolean): Window => {
  if (held) return { top: top + added > MOST ? STEP * 2 : Math.max(STEP, top + added), bottom: 0 };
  const next = Math.max(STEP, top + added);
  // Below a reader who is somewhere else nothing has to be drawn beyond what may be.
  return { top: next, bottom: Math.max(0, bottom + (bottom > 0 ? added : 0), next - MOST) };
};

export interface Box {
  readonly top: number;
  /** Of the box, and of all that is drawn in it. */
  readonly height: number;
  readonly content: number;
}

/** So near the end a reader counts as there. */
const NEAR = 48;
/** So many heights of the box before an edge the next blocks are drawn. */
const AHEAD = 1.5;

export const distance = (box: Box): number => Math.max(0, box.content - box.height - box.top);

/**
 * Whether the reader follows the end. Only scrolling up leaves it: what grows below moves the end
 * away without anybody having moved.
 */
export const follows = (was: boolean, before: number, box: Box): boolean => {
  if (distance(box) <= NEAR) return true;
  return was && box.top >= before - 1;
};

export const nearTop = (box: Box): boolean => box.top < box.height * AHEAD;
export const nearEnd = (box: Box): boolean => distance(box) < box.height * AHEAD;

/** Where a report is read from: its head on top, unless all of it fits. */
export const reportTop = (box: Box, head: number): number =>
  Math.max(0, Math.min(box.content - box.height, head));
