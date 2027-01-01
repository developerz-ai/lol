// Where the reader is in the transcript, held still while blocks come and go around it: at the
// end when they follow, else on the block they read, and on a report's head when a run ends.
import { type Box, distance, follows, reportTop } from './window';

/** The parts of an element it needs. */
export interface ScrollBox {
  scrollTop: number;
  readonly clientHeight: number;
  readonly scrollHeight: number;
}

/** One block as it lies in the box: `offsetTop` counts from the top of what scrolls. */
export interface ScrollRow {
  readonly offsetTop: number;
  readonly offsetHeight: number;
  readonly isConnected: boolean;
}

/** What stands above a report's head when it is scrolled to. */
const AIR = 12;

export interface Scroller {
  /** The reader follows the end. */
  pinned(): boolean;
  /** The reader scrolled. */
  moved(): void;
  /** Something changed: puts the reader back. `report`: a run just ended with this block. */
  settle(report?: { readonly key: string; readonly row: ScrollRow }): void;
  toEnd(): void;
  /** Something else scrolls it from now on, or it was not shown: that moved nobody. Before `settle`. */
  returned(): void;
  box(): Box;
}

export const createScroller = (element: ScrollBox, rows: () => ArrayLike<ScrollRow>): Scroller => {
  let pinned = true;
  let last = element.scrollTop;
  let anchor: { readonly row: ScrollRow; readonly into: number } | undefined;
  /** Of the end, for when the block that was read is gone. */
  let fromEnd = 0;
  let shown: string | undefined;

  const box = (): Box => ({
    top: element.scrollTop,
    height: element.clientHeight,
    content: element.scrollHeight,
  });

  /** The first block that shows; they lie in order. */
  const first = (top: number): ScrollRow | undefined => {
    const all = rows();
    let low = 0;
    let high = all.length;
    while (low < high) {
      const middle = (low + high) >> 1;
      const row = all[middle];
      if (row !== undefined && row.offsetTop + row.offsetHeight <= top) low = middle + 1;
      else high = middle;
    }
    return all[low];
  };

  const note = (): void => {
    const now = box();
    last = now.top;
    fromEnd = now.content - now.top;
    const row = first(now.top);
    anchor = row === undefined ? undefined : { row, into: now.top - row.offsetTop };
  };

  const move = (top: number): void => {
    // Written only when it differs: on a phone a write ends the swing of a scroll.
    if (Math.abs(element.scrollTop - top) >= 1) element.scrollTop = top;
  };

  /**
   * How far the reader scrolled since it was noted: the browser tells it with the next frame, and
   * a page may be put before the rest until then. A box that got shorter moves them too: at its
   * end that is no scrolling.
   */
  const slid = (now: Box): number => {
    const by = now.top - last;
    return by < 0 && distance(now) === 0 ? 0 : by;
  };

  return {
    pinned: () => pinned,
    box,
    moved: () => {
      pinned = follows(pinned, last, box());
      note();
    },
    settle: (report) => {
      const now = box();
      const by = slid(now);
      if (by < 0) pinned = follows(pinned, last, now);
      if (report !== undefined && report.key !== shown && pinned) {
        shown = report.key;
        move(reportTop(now, report.row.offsetTop - AIR));
        pinned = distance(box()) === 0;
      } else if (pinned) {
        move(Math.max(0, now.content - now.height));
      } else if (anchor?.row.isConnected === true) {
        move(anchor.row.offsetTop + anchor.into + by);
      } else {
        move(Math.max(0, now.content - fromEnd + by));
      }
      note();
    },
    returned: () => {
      last = element.scrollTop;
    },
    toEnd: () => {
      pinned = true;
      const now = box();
      move(Math.max(0, now.content - now.height));
      note();
    },
  };
};
