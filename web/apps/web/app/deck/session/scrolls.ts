// What scrolls the transcript: its own box, or in a low window the page, of which it is a part then
// (DESIGN.md, Layout).
import type { ScrollBox } from './scroller';

export interface Scrolls extends ScrollBox {
  /** Something has another size: answers whether the transcript is now scrolled by the other one, or is back. */
  look(): boolean;
  /** The page shows something else, a terminal, and what it scrolls is that. */
  isAway(): boolean;
}

type Scrolled = Pick<HTMLElement, 'scrollHeight' | 'clientHeight' | 'getBoundingClientRect'> & {
  scrollTop: number;
};

export const scrollsOf = (
  box: Scrolled,
  page: Scrolled | null,
  scrollsItself: () => boolean,
): Scrolls => {
  let by = box;
  let isAway = false;
  /** What lies over the transcript in all that the page scrolls. */
  const above = (): number =>
    by === box
      ? 0
      : box.getBoundingClientRect().top - by.getBoundingClientRect().top + by.scrollTop;
  return {
    get scrollTop() {
      return by.scrollTop - above();
    },
    set scrollTop(top) {
      by.scrollTop = top + above();
    },
    get clientHeight() {
      return by.clientHeight;
    },
    get scrollHeight() {
      return by.scrollHeight - above();
    },
    look: () => {
      const [was, wasAway] = [by, isAway];
      by = page === null || scrollsItself() ? box : page;
      // A box that is not shown has no height, and a page has always one.
      isAway = by !== box && box.clientHeight === 0;
      return !isAway && (wasAway || by !== was);
    },
    isAway: () => isAway,
  };
};
