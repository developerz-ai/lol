// The text of a file is another one all at once, as an agent has written it: where what somebody
// looks at, or has marked, is by now.
import { type Hunk, hunksOf } from '../diff/hunks';
import { lineAt } from '../paint';

/** The line that takes the place of this one; in a piece that was changed as far down as it was. */
export const lineAfter = (hunks: readonly Hunk[], line: number): number => {
  let moved = line;
  for (const { was, now } of hunks) {
    if (line < was[0]) break;
    if (line < was[1]) return Math.min(now[0] + line - was[0], Math.max(now[0], now[1] - 1));
    moved = line + now[1] - was[1];
  }
  return moved;
};

const startsOf = (text: string): readonly number[] => [
  0,
  ...Array.from(text.matchAll(/\n/g), ({ index }) => index + 1),
];

export interface Followed {
  readonly line: (line: number) => number;
  readonly place: (at: number) => number;
}

export const follow = (was: string, now: string): Followed => {
  const hunks = hunksOf(was, now);
  const [before, after] = [startsOf(was), startsOf(now)];
  const line = (at: number): number => Math.min(lineAfter(hunks, at), after.length - 1);
  return {
    line,
    place: (at) => {
      const own = lineAt(before, at);
      const next = line(own);
      const end = (after[next + 1] ?? now.length + 1) - 1;
      return Math.min((after[next] ?? 0) + at - (before[own] ?? 0), end);
    },
  };
};
