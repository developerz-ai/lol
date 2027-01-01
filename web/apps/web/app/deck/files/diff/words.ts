// Which lines of a change are two versions of the same one, and what of such a line is another word:
// it is seen at once, and the rest of the line need not be read again.
import { compare } from './compare';

/** Letters `from` up to and without `to` of a line. */
export type Letters = readonly [from: number, to: number];

export interface Words {
  readonly was: readonly Letters[];
  readonly now: readonly Letters[];
}

/** A longer line is packed for a machine. It has no colours either. */
const LONG = 2000;
/** With less than this of it left, a line is another line, and marks all over it say nothing. */
const LEAST_LEFT = 1 / 3;

/** A number with its point is one word, and so is `1.16.3`. */
const PART = /\d+(?:\.\d+)+|[\p{L}\p{M}\p{N}_]+|\s+|[^\p{L}\p{M}\p{N}_\s]/gu;
const cut = (line: string): readonly string[] => line.match(PART) ?? [];

/** Between two words that differ these do not part them: `that.last.title` is one mark. */
const JOINS = /^(?:\s+|[.:/-])$/;

/** Of the parts those that differ, as letters. */
const lettersOf = (parts: readonly string[], differs: Uint8Array): readonly Letters[] => {
  const found: [number, number][] = [];
  let at = 0;
  for (const [n, part] of parts.entries()) {
    if (differs[n] === 1) {
      const last = found.at(-1);
      const isNext = last?.[1] === at;
      const between = parts[n - 1] ?? '';
      const isNear = last?.[1] === at - between.length && JOINS.test(between);
      if (last !== undefined && (isNext || isNear)) last[1] = at + part.length;
      else found.push([at, at + part.length]);
    }
    at += part.length;
  }
  return found;
};

/** None where they are the same, or have next to nothing in common. */
export const wordsOf = (was: string, now: string): Words | undefined => {
  if (was === now || was.length > LONG || now.length > LONG) return undefined;
  const [before, after] = [cut(was), cut(now)];
  const differs = compare(before, after);
  const count = (parts: readonly string[], isLeft: (n: number) => boolean): number =>
    parts.reduce((sum, part, n) => sum + (isLeft(n) ? part.trim().length : 0), 0);
  const left = count(before, (n) => differs.was[n] === 0);
  const all = Math.max(...[before, after].map((parts) => count(parts, () => true)));
  if (left < all * LEAST_LEFT) return undefined;
  return { was: lettersOf(before, differs.was), now: lettersOf(after, differs.now) };
};

/** Of two lines the share they begin and end with alike, without the space around them. */
const likeness = (one: string, other: string): number => {
  const [a, b] = [one.trim(), other.trim()];
  const most = Math.max(a.length, b.length);
  if (most === 0) return 1;
  const least = Math.min(a.length, b.length);
  let begin = 0;
  while (begin < least && a[begin] === b[begin]) begin += 1;
  let end = 0;
  while (end < least - begin && a[a.length - 1 - end] === b[b.length - 1 - end]) end += 1;
  return (begin + end) / most;
};

/** Lines that are less alike are not the same one. */
const ALIKE = 0.4;
/** Each line is held against each other one: only in a change somebody reads word by word. */
const MOST_TRIES = 400;

/** The lines of a change that are versions of each other, from top to bottom. */
export const pairsOf = (
  was: readonly string[],
  now: readonly string[],
): readonly (readonly [was: number, now: number])[] => {
  const byPlace = was.length === now.length ? was.map((_, n) => [n, n] as const) : [];
  const [rows, columns] = [was.length, now.length];
  if (rows * columns > MOST_TRIES) return byPlace;
  const alike = was.map((one) => now.map((other) => likeness(one, other)));
  const scoreOf = (a: number, b: number): number => {
    const share = alike[a]?.[b] ?? 0;
    return share < ALIKE ? Number.NEGATIVE_INFINITY : share;
  };
  /** As much likeness as can be had from these two lines on. */
  const best = Array.from({ length: rows + 1 }, () => new Float64Array(columns + 1));
  const from = (a: number, b: number): number => best[a]?.[b] ?? 0;
  for (let a = rows - 1; a >= 0; a -= 1) {
    for (let b = columns - 1; b >= 0; b -= 1) {
      const paired = from(a + 1, b + 1) + scoreOf(a, b);
      (best[a] as Float64Array)[b] = Math.max(paired, from(a + 1, b), from(a, b + 1));
    }
  }
  const pairs: (readonly [number, number])[] = [];
  let [a, b] = [0, 0];
  while (a < rows && b < columns) {
    if (from(a, b) === from(a + 1, b)) a += 1;
    else if (from(a, b) === from(a, b + 1)) b += 1;
    else {
      pairs.push([a, b]);
      a += 1;
      b += 1;
    }
  }
  return pairs.length === 0 ? byPlace : pairs;
};
