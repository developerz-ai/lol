// The rows of the view of the changes: what stands on each line of it, in one column or side by
// side, and which of the lines nobody changed are folded away.
import type { PaintedLine } from '../paint';
import type { Hunk, Lines } from './hunks';
import { type Letters, pairsOf } from './words';

/**
 * One row. A line that is the same in both texts has both numbers; side by side so has a row of a
 * change, as far as there is a line on both sides. All lines count from 0.
 */
export interface Row {
  /** The same row has the same key when the text has changed again. */
  readonly key: string;
  readonly isSame: boolean;
  readonly was?: number | undefined;
  readonly now?: number | undefined;
  /** Two versions of one line: their words are compared. */
  readonly pair?: readonly [was: number, now: number] | undefined;
}

/** Rows that are laid out, and get their colours, together. */
export interface Chunk {
  readonly key: string;
  readonly rows: readonly Row[];
}

export type Part =
  | (Chunk & { readonly kind: 'same' })
  /** Lines of the text before, out of sight until somebody asks for them. */
  | { readonly kind: 'fold'; readonly key: string; readonly lines: Lines }
  | {
      readonly kind: 'hunk';
      readonly key: string;
      readonly hunk: Hunk;
      readonly chunks: readonly Chunk[];
    };

/** Parts that are laid out together. */
export interface Group {
  readonly key: string;
  readonly parts: readonly Part[];
  /** About as many lines as they take. */
  readonly lines: number;
}

export interface Given {
  /** The lines of both texts. */
  readonly was: readonly string[];
  readonly now: readonly string[];
  readonly hunks: readonly Hunk[];
  /** Lines of the text before that somebody has unfolded. */
  readonly opened: readonly Lines[];
  readonly isWide: boolean;
}

const CHUNK = 80;
/** As many lines around a change say where it is. */
const AROUND = 3;
/** Up to here all of them are shown: a fold would hide next to nothing. */
const SHORT = 8;
/** What is left between two places that were unfolded is not worth a fold when it is less. */
const LEAST_FOLD = 3;

const range = (from: number, to: number): readonly number[] =>
  Array.from({ length: Math.max(0, to - from) }, (_, n) => from + n);

/** One column: what is gone, then what came. */
const below = (
  hunk: Hunk,
  pairs: readonly (readonly [number, number])[],
): readonly Omit<Row, 'key'>[] => {
  const [ofWas, ofNow] = [new Map(pairs), new Map(pairs.map(([was, now]) => [now, was]))];
  return [
    ...range(...hunk.was).map((was) => {
      const now = ofWas.get(was);
      return { isSame: false, was, pair: now === undefined ? undefined : ([was, now] as const) };
    }),
    ...range(...hunk.now).map((now) => {
      const was = ofNow.get(now);
      return { isSame: false, now, pair: was === undefined ? undefined : ([was, now] as const) };
    }),
  ];
};

/** Two columns: a pair is on one row, and what is between two of them is filled up from the top. */
const beside = (
  hunk: Hunk,
  pairs: readonly (readonly [number, number])[],
): readonly Omit<Row, 'key'>[] => {
  const rows: Omit<Row, 'key'>[] = [];
  let [a, b] = [hunk.was[0], hunk.now[0]];
  const fill = (toWas: number, toNow: number): void => {
    while (a < toWas || b < toNow) {
      rows.push({
        isSame: false,
        was: a < toWas ? a : undefined,
        now: b < toNow ? b : undefined,
      });
      if (a < toWas) a += 1;
      if (b < toNow) b += 1;
    }
  };
  for (const pair of pairs) {
    fill(...pair);
    rows.push({ isSame: false, was: a, now: b, pair });
    a += 1;
    b += 1;
  }
  fill(hunk.was[1], hunk.now[1]);
  return rows;
};

/** The text before stays what it is: a line of it is a name for a row. A new line has only its words. */
const keyed = (rows: readonly Omit<Row, 'key'>[], lines: readonly string[]): readonly Row[] => {
  const seen = new Map<string, number>();
  return rows.map((row) => {
    if (row.was !== undefined) return { ...row, key: `-${row.was}` };
    const words = lines[row.now ?? 0] ?? '';
    const before = seen.get(words) ?? 0;
    seen.set(words, before + 1);
    return { ...row, key: `+${before} ${words}` };
  });
};

const hunkOf = ({ was, now, isWide }: Given, hunk: Hunk): Part => {
  const pairs = pairsOf(was.slice(...hunk.was), now.slice(...hunk.now)).map(
    ([a, b]) => [hunk.was[0] + a, hunk.now[0] + b] as const,
  );
  const rows = isWide ? beside(hunk, pairs) : below(hunk, pairs);
  const chunks = range(0, Math.ceil(rows.length / CHUNK)).map((n) => ({
    key: `${isWide ? 'two' : 'one'} ${n}`,
    rows: keyed(rows.slice(n * CHUNK, (n + 1) * CHUNK), now),
  }));
  return { kind: 'hunk', key: `hunk ${hunk.was[0]}`, hunk, chunks };
};

/** Of these lines those that are in none of `opened`. */
const without = (lines: Lines, opened: readonly Lines[]): readonly Lines[] =>
  opened.reduce<readonly Lines[]>(
    (left, [from, to]) =>
      left.flatMap(([a, b]): Lines[] => {
        const parts: Lines[] = [
          [a, Math.min(b, from)],
          [Math.max(a, to), b],
        ];
        return from >= b || to <= a ? [[a, b]] : parts.filter(([begin, end]) => end > begin);
      }),
    [lines],
  );

/** Of 80 lines of the text before, how many stretches there are so far that nobody changed. */
type Stretches = Map<number, number>;

/** Lines that are the same, from `lines[0]` of the text before on, `by` further down in the text now. */
function* sameOf(given: Given, lines: Lines, by: number, told: Stretches): Generator<Part> {
  const [from, to] = lines;
  const isShort = to - from <= SHORT;
  // Nothing stands above the first change or below the last one that would need lines around it.
  const middle: Lines = [
    from === 0 ? from : from + AROUND,
    to === given.was.length ? to : to - AROUND,
  ];
  const folds = isShort
    ? []
    : without(middle, given.opened)
        .filter(([a, b]) => b - a >= LEAST_FOLD)
        .toSorted(([a], [b]) => a - b);
  const shown = function* (a: number, b: number): Generator<Part> {
    // Cut at the same lines, and named by them, whatever was changed around them: a chunk that
    // gets a line more or less is still the same one.
    for (let at = a; at < b; ) {
      const block = Math.floor(at / CHUNK);
      const end = Math.min(b, (block + 1) * CHUNK);
      const nth = told.get(block) ?? 0;
      told.set(block, nth + 1);
      yield {
        kind: 'same',
        key: `${given.isWide ? 'two' : 'one'} ${block} ${nth}`,
        rows: range(at, end).map((was) => ({ key: `${was}`, isSame: true, was, now: was + by })),
      };
      at = end;
    }
  };
  let at = from;
  for (const fold of folds) {
    yield* shown(at, fold[0]);
    yield { kind: 'fold', key: `fold ${fold[1]}`, lines: fold };
    at = fold[1];
  }
  yield* shown(at, to);
}

/** All of it, from top to bottom. */
export const partsOf = (given: Given): readonly Part[] => {
  const parts: Part[] = [];
  const told: Stretches = new Map();
  let [a, b] = [0, 0];
  for (const hunk of given.hunks) {
    parts.push(...sameOf(given, [a, hunk.was[0]], b - a, told), hunkOf(given, hunk));
    [a, b] = [hunk.was[1], hunk.now[1]];
  }
  parts.push(...sameOf(given, [a, given.was.length], b - a, told));
  return parts;
};

/** Of the text before. Fewer, and a browser looks at thousands of places with each frame. */
const TOGETHER = 240;

const beginOf = (part: Part): number => {
  if (part.kind === 'hunk') return part.hunk.was[0];
  return part.kind === 'fold' ? part.lines[0] : (part.rows[0]?.was ?? 0);
};
const linesIn = (part: Part): number => {
  if (part.kind === 'fold') return 1;
  return part.kind === 'same'
    ? part.rows.length
    : part.chunks.reduce((sum, { rows }) => sum + rows.length, 0);
};

/**
 * By the lines of the text before, which stays what it is: a part is in the same group whatever was
 * changed around it.
 */
export const groupsOf = (parts: readonly Part[]): readonly Group[] => {
  const groups: { readonly key: string; readonly parts: Part[]; lines: number }[] = [];
  for (const part of parts) {
    const key = `${Math.floor(beginOf(part) / TOGETHER)}`;
    let group = groups.at(-1);
    if (group?.key !== key) {
      group = { key, parts: [], lines: 0 };
      groups.push(group);
    }
    group.parts.push(part);
    group.lines += linesIn(part);
  }
  return groups;
};

/** Words of a line that are as they were, or others: in the pieces that have one colour each. */
export interface Words {
  readonly isOther: boolean;
  readonly pieces: PaintedLine;
}

/** A line in its colours, cut where its marks begin and end. */
export const wordsIn = (line: PaintedLine, marks: readonly Letters[]): readonly Words[] => {
  const all: { readonly isOther: boolean; readonly pieces: PaintedLine[number][] }[] = [];
  let at = 0;
  for (const [paint, text] of line) {
    const end = at + text.length;
    const cuts = marks.flat().filter((cut) => cut > at && cut < end);
    for (const [n, to] of [...cuts, end].entries()) {
      const from = n === 0 ? at : (cuts[n - 1] ?? at);
      const isOther = marks.some((mark) => from >= mark[0] && from < mark[1]);
      const piece = [paint, text.slice(from - at, to - at)] as const;
      // One mark is one element, whatever colours are in it: it has a line around it.
      const last = all.at(-1);
      if (last?.isOther === isOther) last.pieces.push(piece);
      else all.push({ isOther, pieces: [piece] });
    }
    at = end;
  }
  return all;
};
