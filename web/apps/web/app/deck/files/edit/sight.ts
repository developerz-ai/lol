// What of the text is in sight, and how to bring the rest there. The browser does some of this for a
// field that scrolls by itself; ours lies in what scrolls, with the numbers of the lines over its edge.
import { lineAt, type Painted } from '../paint';
import { follow } from './follow';
import { columnsOf, nudge, offsetIn, placeIn, type Span } from './where';

export interface Sight {
  /** Where the first line in sight begins. */
  readonly top: () => number;
  /** Whether the line of this place is in sight. */
  readonly isIn: (at: number) => boolean;
  /** Scrolls by the least there is to do. `isFar`: somebody goes there, so with some lines around it. */
  readonly reveal: (span: Span, isFar: boolean) => void;
  /** As many lines on as are in sight, and scrolled with it: where in the text that is. */
  readonly page: (at: number, way: 1 | -1) => number;
  /** What the browser has marked in it: the ends, and the words. */
  readonly marked: () => Span | undefined;
  readonly words: () => string;
  readonly mark: (span: Span) => void;
  /** Runs this, which may bring another text: what is in sight stays there, and what is marked. */
  readonly still: (run: () => void) => void;
}

interface Seen {
  /** What scrolls. */
  readonly view: HTMLElement | undefined;
  /** The painted lines. */
  readonly all: HTMLElement | undefined;
  /** As wide as a letter, where the first one of a line stands. */
  readonly ruler: HTMLElement | undefined;
  readonly painted: Painted;
}

export const lineHeight = (element: HTMLElement): number =>
  Number.parseFloat(getComputedStyle(element).lineHeight) || 1;

export const createSight = (now: () => Seen): Sight => {
  const range = (): Range | undefined => {
    const selection = document.getSelection?.();
    return selection == null || selection.rangeCount === 0 ? undefined : selection.getRangeAt(0);
  };
  const marked = (): Span | undefined => {
    const { all } = now();
    const of = range();
    if (all === undefined || of === undefined) return undefined;
    const from = offsetIn(all, of.startContainer, of.startOffset);
    const to = offsetIn(all, of.endContainer, of.endOffset);
    return from === undefined || to === undefined ? undefined : { from, to };
  };
  const mark = ({ from, to }: Span): void => {
    const { all } = now();
    if (all === undefined || document.getSelection === undefined) return;
    const [begin, end] = [placeIn(all, from), placeIn(all, to)];
    if (begin === undefined || end === undefined) return;
    document.getSelection()?.setBaseAndExtent(begin.node, begin.at, end.node, end.at);
  };
  const lineOf = (at: number): number => lineAt(now().painted.starts, at);
  const top = (): number => {
    const { view, painted } = now();
    if (view === undefined) return 0;
    return painted.starts[Math.ceil(view.scrollTop / lineHeight(view))] ?? 0;
  };
  return {
    top,
    isIn: (at) => {
      const { view } = now();
      if (view === undefined) return false;
      const top = lineOf(at) * lineHeight(view) - view.scrollTop;
      return top >= 0 && top < view.clientHeight;
    },
    reveal: ({ from, to }, isFar) => {
      const { view, ruler, painted } = now();
      if (view === undefined || ruler === undefined) return;
      const line = lineOf(from);
      const height = lineHeight(view);
      const [top, room] = [line * height, view.clientHeight];
      const down = nudge(top, top + height, view.scrollTop, view.scrollTop + room - 2 * height);
      if (down !== 0) view.scrollTop = isFar ? top - room / 3 : view.scrollTop + down;
      const begin = painted.starts[line] ?? 0;
      const { width } = ruler.getBoundingClientRect();
      const sideOf = (at: number): number =>
        ruler.offsetLeft + columnsOf(painted.text.slice(begin, at)) * width;
      // A few letters before it say where one is, and at the beginning of a line there are none.
      const before = Math.min(4 * width, sideOf(from) - ruler.offsetLeft);
      const across = nudge(
        ...([sideOf(from) - before, sideOf(to) + 2 * width] as const),
        ...([view.scrollLeft + ruler.offsetLeft, view.scrollLeft + view.clientWidth] as const),
      );
      if (across !== 0) view.scrollLeft += across;
    },
    page: (at, way) => {
      const { view, painted } = now();
      if (view === undefined) return at;
      const height = lineHeight(view);
      const lines = Math.max(1, Math.floor(view.clientHeight / height) - 2);
      view.scrollTop += way * lines * height;
      const line = lineOf(at);
      const { starts, text } = painted;
      const next = Math.max(0, Math.min(starts.length - 1, line + way * lines));
      const end = (starts[next + 1] ?? text.length + 1) - 1;
      return Math.min((starts[next] ?? 0) + at - (starts[line] ?? 0), end);
    },
    ...{ marked, mark },
    words: () => (marked() === undefined ? '' : String(document.getSelection())),
    still: (run) => {
      const { painted: before, view } = now();
      const span = marked();
      const first = lineOf(top());
      run();
      const { line, place } = follow(before.text, now().painted.text);
      // From the very top on somebody sees what is new there.
      if (view !== undefined && view.scrollTop > 0) {
        view.scrollTop += (line(first) - first) * lineHeight(view);
      }
      if (span === undefined || span.from === span.to) return;
      mark({ from: place(span.from), to: place(span.to) });
    },
  };
};
