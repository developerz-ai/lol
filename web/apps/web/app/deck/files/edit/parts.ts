// The lines of a file in parts, each drawn as a whole. After a change only the parts it is in are
// others: the ones above stay as they are, and of those below only the numbers of their lines move.
import type { PaintedLine } from '../paint';

/** Lines that are laid out, and get their colours, together. */
export const PART = 80;

export interface Part {
  /** Its own for as long as it is there. */
  readonly key: number;
  /** The number of the line before it. */
  readonly from: number;
  readonly lines: readonly PaintedLine[];
  /** The next line begins after it. */
  readonly end: '\n' | '';
}

type Bare = Pick<Part, 'key' | 'lines'>;

const isAt = (part: Part, lines: readonly PaintedLine[], from: number): boolean =>
  from >= 0 && part.lines.every((line, n) => line === lines[from + n]);

/** In parts of `PART`; the first has the key of the one it takes the place of. */
const cut = (lines: readonly PaintedLine[], key: number | undefined, next: number): Bare[] => {
  // One that grows is cut only when it is twice as long, not at each line.
  const most = lines.length > 2 * PART ? PART : 2 * PART;
  return Array.from({ length: Math.ceil(lines.length / most) }, (_, n) => ({
    key: n === 0 && key !== undefined ? key : next + n,
    lines: lines.slice(n * most, (n + 1) * most),
  }));
};

/** A line that is as it was is the same object (`repaint`). */
export const partsOf = (
  lines: readonly PaintedLine[],
  before: readonly Part[] = [],
): readonly Part[] => {
  let above = 0;
  let from = 0;
  for (const part of before) {
    if (!isAt(part, lines, from)) break;
    above += 1;
    from += part.lines.length;
  }
  let below = before.length;
  let to = lines.length;
  while (below > above) {
    const part = before[below - 1];
    if (part === undefined || to - part.lines.length < from) break;
    if (!isAt(part, lines, to - part.lines.length)) break;
    below -= 1;
    to -= part.lines.length;
  }
  const next = before.reduce((most, { key }) => Math.max(most, key + 1), 0);
  const parts: readonly Bare[] = [
    ...before.slice(0, above),
    ...cut(lines.slice(from, to), before.slice(above, below)[0]?.key, next),
    ...before.slice(below),
  ];
  let begun = 0;
  return parts.map(({ key, lines: own }, n) => {
    const part: Part = {
      ...{ key, from: begun, lines: own },
      end: n === parts.length - 1 ? '' : '\n',
    };
    begun += own.length;
    return part;
  });
};
