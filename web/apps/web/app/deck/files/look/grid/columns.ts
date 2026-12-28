// How wide the columns are, and which of them are in sight.
import type { Row } from './book';

/** In letters. The widest leaves room for a second column on a phone. */
const MOST = 40;
const LEAST = 4;
/** The room at both sides of the text. */
const ROOM = 3;
/** The names stand in heavier letters than the rows. */
const HEAVY = 1.1;
/** Letters that are as wide as two digits: of China, Japan and Korea, and pictures. */
const WIDE =
  /[\u1100-\u115f\u2e80-\ua4cf\uac00-\ud7a3\uf900-\ufaff\ufe30-\ufe6f\uff00-\uff60\uffe0-\uffe6\u{1f000}-\u{3ffff}]/u;
const CAPITAL = 1.2;

/** In digits, as a browser has no other measure of a letter without drawing it. */
const wide = (text: string): number => {
  let sum = 0;
  for (const sign of text.slice(0, MOST)) {
    if (sign > '\u10ff') sum += WIDE.test(sign) ? 2 : 1;
    else sum += sign >= 'A' && sign <= 'Z' ? CAPITAL : 1;
  }
  return sum;
};

/** From the names and the first rows, and the same from then on: a column that grows while somebody
 *  scrolls takes the others away from under the eye. In digits. */
export const widthsOf = (names: readonly string[], rows: readonly Row[]): readonly number[] =>
  names.map((name, at) => {
    const widest = rows.reduce(
      (most, row) => Math.max(most, wide(row[at]?.text ?? '')),
      wide(name) * HEAVY,
    );
    return ROOM + Math.min(MOST, Math.max(LEAST, widest));
  });

/** Where each begins, and at last where the last one ends. */
export const edgesOf = (widths: readonly number[]): readonly number[] => {
  const edges = [0];
  for (const width of widths) edges.push((edges.at(-1) ?? 0) + width);
  return edges;
};

/** The last edge that is not after `at`. */
const edgeBefore = (edges: readonly number[], at: number): number => {
  let [low, high] = [0, edges.length - 1];
  while (low < high) {
    const middle = Math.ceil((low + high) / 2);
    if ((edges[middle] ?? 0) <= at) low = middle;
    else high = middle - 1;
  }
  return low;
};

/** The columns between these two pixels: from the first to before the second. */
export const between = (
  edges: readonly number[],
  left: number,
  right: number,
): readonly [from: number, to: number] => {
  const count = edges.length - 1;
  const from = Math.min(Math.max(0, count - 1), edgeBefore(edges, left));
  return [from, Math.min(count, edgeBefore(edges, right) + 1)];
};
