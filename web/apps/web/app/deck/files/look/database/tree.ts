// The rows of one table, in their order, by their number: https://www.sqlite.org/fileformat2.html#b_tree_pages
// A table is a tree of pages, and only its last ones say how many rows are on them. So these are read
// once, as far as that is quick, and then again those that somebody looks at.
import { because } from '../errors';
import type { Bytes } from '../source';
import { HEAD, MOST_COUNTED, type Pages } from './pages';
import { Cursor, type Payload } from './record';

/** Of a table that is larger than what is counted, so that a huge one is there as fast as a small one. */
const COUNTED_OF_LARGE = 2 * 1024 * 1024;
/** Taken together for that. */
const STEP = 1024 * 1024;
/** What can still be scrolled through. */
const MOST_ROWS = 1_000_000;
/** SQLite goes no deeper itself. */
const MOST_DEEP = 20;
/** Pages of pages, at first; then twice as many each time. */
const FIRST_INNER = 8;

/** What stands in the first byte of a page. */
const INNER_KEYED = 2;
const INNER = 5;
const KEYED = 10;
const LAST = 13;
const isInner = (kind: number): boolean => kind === INNER || kind === INNER_KEYED;
const isKeyed = (kind: number): boolean => kind === KEYED || kind === INNER_KEYED;

interface Node {
  readonly bytes: Bytes;
  readonly data: DataView;
  readonly kind: number;
  readonly cells: number;
  /** Where it is said where each cell is. */
  readonly from: number;
  readonly usable: number;
}

const nodeOf = (number: number, bytes: Bytes | undefined, usable: number): Node => {
  if (bytes === undefined) throw because('broken');
  const data = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const at = number === 1 ? HEAD : 0;
  const kind = data.getUint8(at);
  const cells = data.getUint16(at + 3);
  const from = at + (isInner(kind) ? 12 : 8);
  const isOne = isInner(kind) || kind === KEYED || kind === LAST;
  if (!isOne || from + 2 * cells > usable) throw because('broken');
  return { bytes, data, kind, cells, from, usable };
};

const cellAt = ({ data, from, cells, usable }: Node, cell: number): number => {
  const at = data.getUint16(from + 2 * cell);
  if (at < from + 2 * cells || at + 4 > usable) throw because('broken');
  return at;
};

/** What a page holds itself of a row that has `size` bytes. */
const partOf = (size: number, isRow: boolean, usable: number): number => {
  const most = isRow ? usable - 35 : Math.floor(((usable - 12) * 64) / 255) - 23;
  if (size <= most) return size;
  const least = Math.floor(((usable - 12) * 32) / 255) - 23;
  const part = least + ((size - least) % (usable - 4));
  return part <= most ? part : least;
};

const payloadOf = (node: Node, cell: number, whole: number): Payload => {
  const cursor = new Cursor(node.bytes, cellAt(node, cell) + (isInner(node.kind) ? 4 : 0));
  const size = cursor.number();
  const key = node.kind === LAST ? cursor.exact() : undefined;
  const part = partOf(size, node.kind === LAST, node.usable);
  const end = cursor.at + part;
  const isWhole = part === size;
  if (size > whole || end + (isWhole ? 0 : 4) > node.usable) throw because('broken');
  return {
    ...{ key, size },
    here: node.bytes.subarray(cursor.at, end),
    next: isWhole ? 0 : node.data.getUint32(end),
  };
};

/** A last page with all of its rows; or one row of a page of pages, as only a table by keys has them. */
interface Span {
  readonly page: number;
  readonly cell?: number;
}

export interface Rows {
  readonly isKeyed: boolean;
  readonly size: number;
  readonly more: boolean;
  read(from: number, to: number): Promise<readonly Payload[]>;
}

export const rowsOf = async (pages: Pages, root: number): Promise<Rows> => {
  const { usable } = pages;
  const node = async (number: number): Promise<Node> =>
    nodeOf(number, (await pages.load([number])).get(number), usable);
  const seen = new Set([root]);
  const most = MOST_COUNTED / pages.size;
  let left = MOST_COUNTED;
  let isCut = false;

  /** What the pages of these are made of. */
  const inside = async (spans: readonly Span[], kind: number): Promise<readonly Span[]> => {
    const next: Span[] = [];
    let step = FIRST_INNER;
    let at = 0;
    while (at < spans.length && next.length <= most) {
      const part = spans.slice(at, at + step);
      at += step;
      step *= 2;
      const inner = part.filter(({ cell }) => cell === undefined).map(({ page }) => page);
      const cost = pages.cost(inner);
      // With long keys, or scattered all over the file, these alone can be more than is read.
      if (next.length > 0 && cost > left) {
        isCut = true;
        break;
      }
      left -= cost;
      const loaded = await pages.load(inner);
      for (const span of part) {
        if (span.cell !== undefined) {
          next.push(span);
          continue;
        }
        const one = nodeOf(span.page, loaded.get(span.page), usable);
        if (one.kind !== kind) throw because('broken');
        for (let cell = 0; cell <= one.cells; cell += 1) {
          const page = one.data.getUint32(cell < one.cells ? cellAt(one, cell) : one.from - 4);
          // A page has one place in a tree; with two there would be no end to it.
          if (seen.has(page)) throw because('broken');
          seen.add(page);
          next.push({ page });
          if (isKeyed(kind) && cell < one.cells) next.push({ page: span.page, cell });
        }
      }
    }
    return next;
  };

  const { kind } = await node(root);
  let spans: readonly Span[] = [{ page: root }];
  for (let deep = 0; ; deep += 1) {
    const [first] = spans;
    if (first === undefined || !isInner((await node(first.page)).kind)) break;
    if (deep === MOST_DEEP) throw because('broken');
    spans = await inside(spans, kind);
    if (spans.length > most) {
      isCut = true;
      spans = spans.slice(0, most);
    }
  }
  const last = isKeyed(kind) ? KEYED : LAST;

  /** The number of the first row of each, and at last of the one after all of them. */
  const starts = [0];
  let size = 0;
  if (isCut) left = COUNTED_OF_LARGE;
  while (starts.length <= spans.length && size < MOST_ROWS) {
    const at = starts.length - 1;
    let part = spans.slice(at, at + Math.max(1, STEP / pages.size));
    const numbers = (): readonly number[] =>
      part.filter(({ cell }) => cell === undefined).map(({ page }) => page);
    while (part.length > 1 && pages.cost(numbers()) > left) part = part.slice(0, part.length >> 1);
    left -= pages.cost(numbers());
    if (left < 0) break;
    const loaded = await pages.load(numbers());
    for (const { page, cell } of part) {
      if (cell === undefined) {
        const one = nodeOf(page, loaded.get(page), usable);
        if (one.kind !== last) throw because('broken');
        size += one.cells;
      } else size += 1;
      starts.push(size);
    }
  }

  /** The one that has this row. */
  const spanOf = (row: number): number => {
    let [low, high] = [0, starts.length - 2];
    while (low < high) {
      const middle = Math.ceil((low + high) / 2);
      if ((starts[middle] ?? 0) <= row) low = middle;
      else high = middle - 1;
    }
    return low;
  };

  return {
    isKeyed: isKeyed(kind),
    size: Math.min(size, MOST_ROWS),
    more: isCut || starts.length <= spans.length || size > MOST_ROWS,
    read: async (from, to) => {
      if (to <= from) return [];
      const first = spanOf(from);
      const wanted = spans.slice(first, spanOf(to - 1) + 1);
      const loaded = await pages.load(wanted.map(({ page }) => page));
      return wanted.flatMap(({ page, cell }, at) => {
        const start = starts[first + at] ?? 0;
        const one = nodeOf(page, loaded.get(page), usable);
        const cells =
          cell === undefined ? Array.from({ length: one.cells }, (_, own) => own) : [cell];
        return cells
          .filter((_, own) => start + own >= from && start + own < to)
          .map((own) => payloadOf(one, own, pages.count * pages.size));
      });
    },
  };
};
