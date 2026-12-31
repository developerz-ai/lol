// Where two texts differ, line by line. The gutter, the view of the changes and "Roll back" all go
// by the same answer.
import { compare } from './compare';

/** Lines `from` up to and without `to`, counted from 0. None when both are the same. */
export type Lines = readonly [from: number, to: number];

/** These lines of the text before stand where those of the text now are. One of the two can be empty. */
export interface Hunk {
  readonly was: Lines;
  readonly now: Lines;
}

/** What the gutter shows beside a text. */
export interface Mark {
  readonly kind: 'added' | 'changed' | 'removed';
  /** Lines of the text now. Of a removal none: it was before line `from`, or after the last one. */
  readonly lines: Lines;
}

/** The lines of a text as they are read. The empty text has none, and no line comes after the last end. */
export const linesOf = (text: string): readonly string[] =>
  text === '' ? [] : (text.endsWith('\n') ? text.slice(0, -1) : text).split('\n');

/**
 * As they are compared: a last line without an end is another one than the same line with it, or a
 * roll back would lose that. No line has an end in it, so this one gets one.
 */
const comparable = (text: string): readonly string[] => {
  const lines = text.split('\n');
  const last = lines.pop();
  if (last !== undefined && last !== '') lines.push(`${last}\n`);
  return lines;
};

const isBlank = (line: string | undefined): boolean => line !== undefined && /^\s*$/.test(line);

/** How far in a line begins; a tab is four letters wide. */
const depth = (line: string): number => {
  let columns = 0;
  for (const letter of line) {
    if (letter === '\t') columns += 4;
    else if (letter === ' ') columns += 1;
    else break;
  }
  return columns;
};

/** More empty lines than these say nothing more about a place. */
const MOST_BLANK = 20;

/** The first line from `at` on, up or down, that says something. */
const spoken = (lines: readonly string[], at: number, step: 1 | -1): number => {
  let n = at;
  while (isBlank(lines[n]) && Math.abs(n - at) < MOST_BLANK) n += step;
  return n;
};

/**
 * How badly a change begins or ends before this line. Best is where a block begins, as far out as
 * can be and after an empty line; a line that only closes what stands above it belongs to that.
 */
const cost = (lines: readonly string[], at: number): number => {
  const next = spoken(lines, at, 1);
  const line = lines[next];
  if (line === undefined) return 0;
  const own = depth(line);
  const before = lines[spoken(lines, at - 1, -1)];
  const after = lines[spoken(lines, next + 1, 1)];
  const isClosing =
    before !== undefined && depth(before) > own && (after === undefined || depth(after) <= own);
  const isParted = next === at && isBlank(lines[at - 1]);
  return own * 8 + (isClosing ? 3 : 0) - (isParted ? 1 : 0);
};

/** Places that are weighed against each other: in a long row of equal lines any is as good. */
const MOST_PLACES = 100;

/**
 * Lines that were added after others like them could be any of these: which ones is a matter of
 * taste. They are moved to touch the change above where they can, as two that touch are one, and
 * otherwise to where a person would say they were added.
 */
const settled = (
  found: readonly Hunk[],
  was: readonly string[],
  now: readonly string[],
): readonly Hunk[] => {
  const moved = (hunk: Hunk, by: number): Hunk => ({
    was: [hunk.was[0] + by, hunk.was[1] + by],
    now: [hunk.now[0] + by, hunk.now[1] + by],
  });
  const joined = (first: Hunk, second: Hunk): Hunk => ({
    was: [first.was[0], second.was[1]],
    now: [first.now[0], second.now[1]],
  });
  /** What moves, when only one side has lines: how it says how far, and where it is best. */
  const mover = (hunk: Hunk) => {
    const isAdded = hunk.was[0] === hunk.was[1];
    if (!isAdded && hunk.now[0] !== hunk.now[1]) return undefined;
    const lines = isAdded ? now : was;
    const [from, to] = isAdded ? hunk.now : hunk.was;
    return {
      up: (room: number): number => {
        let by = 0;
        while (by < room && lines[from - 1 - by] === lines[to - 1 - by]) by += 1;
        return by;
      },
      down: (room: number): number => {
        let by = 0;
        while (by < room && lines[from + by] === lines[to + by]) by += 1;
        return by;
      },
      best: (up: number, down: number): number => {
        let [best, least] = [down, Number.POSITIVE_INFINITY];
        for (let by = down; by >= Math.max(-up, down - MOST_PLACES); by -= 1) {
          const all = up + down === 0 ? 0 : cost(lines, from + by) + cost(lines, to + by);
          if (all < least) [best, least] = [by, all];
        }
        return best;
      },
    };
  };
  const done: Hunk[] = [];
  for (let n = 0; n < found.length; n += 1) {
    let hunk = found[n] as Hunk;
    for (;;) {
      const above = done.at(-1);
      const over = hunk.now[0] - (above?.now[1] ?? 0);
      const move = mover(hunk);
      const up = move?.up(over) ?? 0;
      if (above !== undefined && up === over) {
        done.pop();
        hunk = joined(above, moved(hunk, -up));
        continue;
      }
      const under = (found[n + 1]?.now[0] ?? now.length) - hunk.now[1];
      if (move !== undefined) hunk = moved(hunk, move.best(up, move.down(under)));
      break;
    }
    done.push(hunk);
  }
  return done;
};

/** From top to bottom, none of them touching the next. */
export const hunksOf = (was: string, now: string): readonly Hunk[] => {
  if (was === now) return [];
  const [before, after] = [comparable(was), comparable(now)];
  const differs = compare(before, after);
  const found: Hunk[] = [];
  let [a, b] = [0, 0];
  while (a < before.length || b < after.length) {
    const [from, begin] = [a, b];
    while (differs.was[a] === 1) a += 1;
    while (differs.now[b] === 1) b += 1;
    if (a > from || b > begin) found.push({ was: [from, a], now: [begin, b] });
    a += 1;
    b += 1;
  }
  return settled(found, before, after);
};

export const markOf = ({ was, now }: Hunk): Mark => ({
  kind: was[0] === was[1] ? 'added' : now[0] === now[1] ? 'removed' : 'changed',
  lines: now,
});

/** Where a line begins in a text; past the last one it is the end. */
const placeOf = (text: string, line: number): number => {
  let at = 0;
  for (let n = 0; n < line && at < text.length; n += 1)
    at = text.indexOf('\n', at) + 1 || text.length;
  return at;
};

/** The text now with this one change rolled back. */
export const applied = (was: string, now: string, hunk: Hunk): string =>
  now.slice(0, placeOf(now, hunk.now[0])) +
  was.slice(placeOf(was, hunk.was[0]), placeOf(was, hunk.was[1])) +
  now.slice(placeOf(now, hunk.now[1]));
