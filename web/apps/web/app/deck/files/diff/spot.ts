// Which of the changes somebody is at, and where that is on the page. They go from one to the next
// by a key, or scroll; and the text may change around them meanwhile.
import { createMemo, createSignal, untrack } from 'solid-js';
import type { Hunk } from './hunks';
import type { Way } from './step-key';

export interface Spot {
  /** The number of the change one is at, from 0. None between two of them. */
  current(): number | undefined;
  /** Of a change its number. */
  place(hunk: Hunk): number | undefined;
  /** This element scrolls. */
  within(view: HTMLElement): void;
  /** Where a change is on the page; without an element it is gone from there. */
  at(hunk: Hunk, element: HTMLElement | undefined): void;
  /** To the next one, or the one before. False when there is none. */
  step(way: Way): boolean;
  /**
   * For each layout once: brings the one that somebody was at into sight, or else the first one.
   * `isBack`: the last one, as they come from what is after it.
   */
  begin(layout: boolean | undefined, isBack?: boolean): void;
  /** Somebody has scrolled. */
  look(): void;
  /** Before other lines are drawn: what is on top stays there when the returned function is called. */
  hold(): () => void;
}

/** So far down from the top a change begins: the lines before it say where it is. */
const SHARE = 1 / 3;

const topOf = (element: Element): number => element.getBoundingClientRect().top;

/** The first of these that is not all above `top`. */
const firstBelow = (all: ArrayLike<Element>, top: number): Element | undefined =>
  Array.from(all).find((each) => each.getBoundingClientRect().bottom > top);

/** Most browsers do by themselves what `hold` is for, also when a line far above gets its height. */
const isHeld = (): boolean => globalThis.CSS?.supports('overflow-anchor', 'auto') ?? false;

export const createSpot = (hunks: () => readonly Hunk[]): Spot => {
  /** By the line of the text before that a change begins at: that one stays what it is. */
  const elements = new Map<number, HTMLElement>();
  const [line, setLine] = createSignal<number>();
  const places = createMemo(() => new Map(hunks().map(({ was }, n) => [was[0], n])));
  /** The last change that begins at that line or above it; -1 when all of them are below. */
  const last = createMemo(() => {
    const at = line();
    return at === undefined ? -1 : hunks().findLastIndex(({ was }) => was[0] <= at);
  });
  const current = createMemo(() => {
    // One that was written back is no more: then one is between two of them.
    const hunk = hunks()[last()];
    return hunk !== undefined && (line() ?? -1) <= hunk.was[1] ? last() : undefined;
  });
  let view: HTMLElement | undefined;
  /** Where this has scrolled to. Somewhere else, and it was somebody's hand. */
  let placed: number | undefined;
  let begun: boolean | undefined;

  const goTo = (hunk: Hunk | undefined): boolean => {
    const element = hunk && elements.get(hunk.was[0]);
    if (hunk === undefined || element === undefined || view === undefined) return false;
    view.scrollTop += topOf(element) - topOf(view) - view.clientHeight * SHARE;
    placed = view.scrollTop;
    setLine(hunk.was[0]);
    return true;
  };
  return {
    current,
    place: (hunk) => places().get(hunk.was[0]),
    within: (element) => {
      view = element;
    },
    at: (hunk, element) => {
      if (element === undefined) elements.delete(hunk.was[0]);
      else elements.set(hunk.was[0], element);
    },
    step: (way) => {
      const from = last();
      if (way === 1) return goTo(hunks()[from + 1]);
      return goTo(hunks()[current() === undefined ? from : from - 1]);
    },
    begin: (layout, isBack = false) => {
      if (layout === begun) return;
      begun = layout;
      // Once: what changes later moves nobody.
      if (layout === undefined) return;
      const [all, was] = untrack(() => [hunks(), last()] as const);
      goTo(was >= 0 ? all[was] : isBack ? all.at(-1) : all[0]);
    },
    look: () => {
      if (view === undefined || view.scrollTop === placed) return;
      placed = undefined;
      // At its end nothing comes up to there any more: what is below is seen as well as it can be.
      if (view.scrollTop + view.clientHeight >= view.scrollHeight - 1) {
        setLine(hunks().at(-1)?.was[0]);
        return;
      }
      // Where `goTo` puts one, and a little below for what a browser rounds.
      const at = topOf(view) + view.clientHeight * SHARE + 2;
      const all = hunks();
      let [low, high] = [0, all.length];
      while (low < high) {
        const middle = (low + high) >> 1;
        const element = elements.get(all[middle]?.was[0] ?? -1);
        if (element !== undefined && topOf(element) <= at) low = middle + 1;
        else high = middle;
      }
      setLine(all[low - 1]?.was[0]);
    },
    hold: () => {
      const element = view;
      if (element === undefined || isHeld()) return () => undefined;
      const top = topOf(element);
      const chunk = firstBelow(element.querySelectorAll('[data-chunk]'), top);
      const row = chunk && (firstBelow(chunk.children, top) ?? chunk);
      if (row === undefined) return () => undefined;
      const before = topOf(row);
      return () => {
        if (!row.isConnected) return;
        const isPlaced = element.scrollTop === placed;
        element.scrollTop += topOf(row) - before;
        if (isPlaced) placed = element.scrollTop;
      };
    },
  };
};
