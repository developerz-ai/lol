// The paths in a terminal as links: under the pointer one is underlined when there is such a file or
// folder, and pressed it opens. The server is asked when somebody points at a line or presses, once
// for all that is in the line, and never for what is only printed. Loaded with the first of either.
import { type FoundPath, MOST_FIND_PATHS } from '@web/protocol';
import type { ILink, Terminal } from '@xterm/xterm';
import { MOST_LETTERS, type PathSpan, pathsIn } from './paths';
import type { Cell } from './select';
import type { Finger } from './touch';

/** What a terminal needs of the page for the paths in it. */
export interface PathHost {
  /** The folders a path may be meant from, the likeliest first; empty while nobody knows. */
  readonly dirs: () => readonly string[];
  /** For each path what is there, or `null`. */
  readonly find: (
    dirs: readonly string[],
    paths: readonly string[],
  ) => Promise<readonly (FoundPath | null)[]>;
  readonly open: (found: FoundPath, line: number | undefined) => void;
}

export interface PathLinks {
  /**
   * A click or a tap on this cell: what stands there now is read and asked for at once. What it
   * answers opens it, when there is such a file.
   */
  press(cell: Cell): Promise<(() => void) | undefined>;
  dispose(): void;
}

export interface PathLinksInput {
  readonly terminal: Terminal;
  /** What xterm hears the pointer on. */
  readonly drawnIn: () => HTMLElement;
  /** Where the pointer is by now; `undefined`: it is a finger, which points at nothing. */
  readonly pointer: Finger | undefined;
  readonly host: PathHost;
  readonly later: (fn: () => void, ms: number) => () => void;
  readonly now: () => number;
}

/** A pointer on its way over the terminal asks for nothing. */
const REST_MS = 60;
/** An agent makes files all the time: one that is not there may be there soon. */
const KEEP_MS = 60_000;
const KEEP_NONE_MS = 5_000;
/** As far as a path goes on over the ends of rows, in cells. */
const FAR = 2048;
/** With its marks. A program can pile thousands of them up in one cell: that is no name. */
const MOST_IN_CELL = 16;

interface Line {
  readonly text: string;
  /** Of each letter its first cell and its last, counted from the top of the buffer. */
  readonly from: readonly number[];
  readonly to: readonly number[];
}

/** The line that this row is part of: a terminal cuts a long one into rows. */
export const lineAt = ({ buffer, cols }: Pick<Terminal, 'buffer' | 'cols'>, row: number): Line => {
  const { active } = buffer;
  const most = Math.ceil(FAR / cols);
  let top = row;
  while (row - top < most && top > 0 && active.getLine(top)?.isWrapped === true) top -= 1;
  let text = '';
  const from: number[] = [];
  const to: number[] = [];
  const cell = active.getNullCell();
  for (let y = top; y <= row + most; y += 1) {
    const line = active.getLine(y);
    if (line === undefined || (y > top && !line.isWrapped)) break;
    for (let x = 0; x < cols; x += 1) {
      line.getCell(x, cell);
      const width = cell.getWidth();
      // The second half of a wide letter.
      if (width === 0) continue;
      const letter = cell.getChars();
      if (text.length + MOST_IN_CELL > MOST_LETTERS) return { text, from, to };
      // The last cell stays empty when a wide letter had no room in it.
      if (letter === '' && x === cols - 1) {
        const next = active.getLine(y + 1);
        if (next?.isWrapped === true && next.getCell(0)?.getWidth() === 2) continue;
      }
      const shown = letter === '' || letter.length > MOST_IN_CELL ? ' ' : letter;
      text += shown;
      for (let unit = 0; unit < shown.length; unit += 1) {
        from.push(y * cols + x);
        to.push(y * cols + x + width - 1);
      }
    }
  }
  return { text, from, to };
};

interface Placed extends PathSpan {
  readonly text: string;
  /** In cells of the buffer; `to` is the last one. */
  readonly from: number;
  readonly to: number;
}

const placedIn = (terminal: Terminal, row: number): readonly Placed[] => {
  const { text, from, to } = lineAt(terminal, row);
  return pathsIn(text).map((span) => ({
    ...span,
    text: text.slice(span.start, span.end),
    from: from[span.start] ?? 0,
    to: to[span.end - 1] ?? 0,
  }));
};

export const pathLinks = (input: PathLinksInput): PathLinks => {
  const { terminal, host, later, now } = input;
  const kept = new Map<string, { readonly found: FoundPath | null; readonly until: number }>();
  let gone = false;

  const keyOf = (path: string): string => [...host.dirs(), path].join('\n');
  const read = (path: string): FoundPath | null | undefined => {
    const one = kept.get(keyOf(path));
    return one === undefined || one.until < now() ? undefined : one.found;
  };
  /** `undefined`: nobody has asked yet, or not lately. */
  const foundOf = ({ path, or }: PathSpan): FoundPath | null | undefined => {
    const found = read(path);
    return found === null && or !== undefined ? read(or) : found;
  };

  const unknownIn = (spans: readonly PathSpan[]): readonly string[] => {
    const all = new Set(spans.flatMap(({ path, or }) => (or === undefined ? [path] : [path, or])));
    return [...all].filter((path) => read(path) === undefined).slice(0, MOST_FIND_PATHS);
  };
  /** Never rejects: without an answer a path is text, as it was. */
  const send = async (paths: readonly string[]): Promise<void> => {
    const keys = paths.map(keyOf);
    // The server is away, or its relay is older than this page and does not know the question.
    const found = await host.find(host.dirs(), paths).catch(() => []);
    for (const [old, { until }] of kept) if (until < now()) kept.delete(old);
    keys.forEach((each, at) => {
      const one = found[at] ?? null;
      kept.set(each, { found: one, until: now() + (one === null ? KEEP_NONE_MS : KEEP_MS) });
    });
  };
  let isAsking = false;
  /** Asked for meanwhile: the latest alone, and a press before what is only pointed at. */
  let next: { spans: readonly PathSpan[]; isPress: boolean; done: () => void } | undefined;
  /** One question at a time: a server that is slow would have hundreds of them waiting. */
  const ask = async (spans: readonly PathSpan[], isPress = false): Promise<void> => {
    if (unknownIn(spans).length === 0) return;
    if (isAsking) {
      if (next?.isPress === true && !isPress) return;
      next?.done();
      await new Promise<void>((done) => {
        next = { spans, isPress, done };
      });
      return;
    }
    isAsking = true;
    await send(unknownIn(spans));
    isAsking = false;
    const after = next;
    next = undefined;
    if (after === undefined) return;
    if (gone) after.done();
    else void ask(after.spans, after.isPress).then(after.done);
  };

  let { pointer } = input;
  /** There are links for the line the pointer was on when it left. */
  let isStale = false;
  let rest = (): void => {};
  /**
   * xterm asks for the links of a line once, when the pointer comes to it, and shows none of any
   * kind before all have answered. So it is told at once what is known, and when there is more, the
   * pointer goes to the next line and back, for xterm alone.
   */
  const poke = (): void => {
    if (pointer === undefined) {
      isStale = true;
      return;
    }
    const drawn = input.drawnIn();
    const { top, height } = drawn.getBoundingClientRect();
    const row = height / terminal.rows;
    const { x: clientX, y } = pointer;
    for (const clientY of [y - top < row ? y + row : y - row, y]) {
      drawn.dispatchEvent(new MouseEvent('mousemove', { clientX, clientY }));
    }
  };

  const linkOf = ({ from, to, text }: Placed): ILink => {
    const { cols } = terminal;
    return {
      text,
      range: {
        start: { x: (from % cols) + 1, y: Math.floor(from / cols) + 1 },
        end: { x: (to % cols) + 1, y: Math.floor(to / cols) + 1 },
      },
      // `press` does it, which also hears a click that came before the answer.
      activate: () => {},
    };
  };
  const provider = {
    provideLinks: (y: number, answer: (links: ILink[] | undefined) => void): void => {
      const { cols, modes } = terminal;
      // A program that has the mouse has all of it.
      const isTaken = modes.mouseTrackingMode !== 'none';
      const spans = (isTaken ? [] : placedIn(terminal, y - 1)).filter(
        ({ from, to }) => from < y * cols && to >= (y - 1) * cols,
      );
      answer(spans.filter((span) => Boolean(foundOf(span))).map(linkOf));
      rest();
      if (spans.every((span) => foundOf(span) !== undefined)) return;
      rest = later(() => {
        const turn = rest;
        void ask(spans).then(() => {
          if (!gone && rest === turn && spans.some((span) => Boolean(foundOf(span)))) poke();
        });
      }, REST_MS);
    },
  };

  const undo: (() => void)[] = [() => rest()];
  if (pointer !== undefined) {
    const drawn = input.drawnIn();
    const moved = ({ clientX: x, clientY: y }: MouseEvent): void => {
      pointer = { x, y };
      if (!isStale) return;
      isStale = false;
      poke();
    };
    const left = (): void => {
      pointer = undefined;
    };
    drawn.addEventListener('mousemove', moved);
    drawn.addEventListener('mouseleave', left);
    const registered = terminal.registerLinkProvider(provider);
    undo.push(
      () => drawn.removeEventListener('mousemove', moved),
      () => drawn.removeEventListener('mouseleave', left),
      () => registered.dispose(),
    );
    // It is on a line already.
    poke();
  }

  let presses = 0;
  return {
    press: async ({ col, row }) => {
      presses += 1;
      const turn = presses;
      const at = row * terminal.cols + col;
      const spans = placedIn(terminal, row);
      const span = spans.find(({ from, to }) => from <= at && at <= to);
      if (span === undefined) return undefined;
      await ask([span, ...spans], true);
      const found = foundOf(span);
      return () => {
        if (found && !gone && turn === presses) host.open(found, span.line);
      };
    },
    dispose: () => {
      gone = true;
      for (const each of undo) each();
    },
  };
};
