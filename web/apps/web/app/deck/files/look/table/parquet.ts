// The first rows of a Parquet file, and its columns: https://parquet.apache.org/docs/file-format/
// Its end says where everything is, so what is not shown is not read.
import type { AppCatalog } from '@web/i18n';
import { decimal, bytes as sizeOf } from '../../../parts/format';
import { because, toldIn } from '../errors';
import type { Book, Cell, Table } from '../grid/book';
import type { Stage } from '../viewer';
import { MOST_CELLS, MOST_COLUMNS, MOST_ROWS } from './cells';
import { type Column, columnsOf } from './parquet/columns';
import { type Footer, footerOf } from './parquet/footer';
import { Strip } from './parquet/pages';
import { codecOf, isUnpacked, Reach } from './parquet/reach';

/** How long the foot is, and the sign of such a file; of one with a password it is another sign. */
const TAIL = 8;
const [SIGN, LOCKED] = ['PAR1', 'PARE'];
/** What comes with that at first: as a rule all of the foot. */
const FIRST = 64 * 1024;
const MOST_FOOT = 16 * 1024 * 1024;
/** Groups of rows that are not larger than this together are shown whole. */
const MOST_WHOLE = 16 * 1024 * 1024;
/** So many rows are there of larger ones, as far as there is room for them. */
const LEAST_ROWS = 10_000;
/** Read at once: where all of a group is shown its parts lie side by side, else they are far apart. */
const [WHOLE_STEP, STEP] = [1024 * 1024, 128 * 1024];
/** Columns times groups of rows, whatever the foot says is there of them: each of these is looked at. */
const MOST_PARTS = 500_000;
/** Of the columns that are not shown so many are named, and so many reasons. */
const MOST_NAMED = 10;

const footIn = async ({ source, still }: Stage): Promise<Footer> => {
  const size = await source.size();
  const tail = await still(source.read(Math.max(0, size - FIRST), FIRST));
  const end = tail.length - TAIL;
  const sign = new TextDecoder().decode(tail.subarray(-4));
  if (sign === LOCKED) throw because('locked');
  if (end < 0 || sign !== SIGN) throw because('broken');
  const length = new DataView(tail.buffer, tail.byteOffset).getUint32(end, true);
  if (length > MOST_FOOT) throw because('tooLong');
  const from = size - TAIL - length;
  if (from < 0) throw because('broken');
  if (length <= end) return footerOf(tail.subarray(end - length, end), from);
  return footerOf(await still(source.read(from, length)), from);
};

const NOTHING: Cell = { text: '' };

/** Why a column is not among the rows. */
type Why = keyof AppCatalog['look']['parquet']['why'];
const WHYS: ReadonlySet<string | undefined> = new Set<Why>([
  ...(['nested', 'packing', 'encoded', 'locked', 'broken', 'tooBig'] as const),
]);

/** The columns that are not among the rows, under the reason that they have in common. */
class Absent {
  readonly #names = new Map<string, { why: Why; name: string; names: string[] }>();

  add(column: string, why: Why, name = ''): void {
    const key = `${why} ${name}`;
    const known = this.#names.get(key) ?? { why, name, names: [] };
    known.names.push(column);
    this.#names.set(key, known);
  }

  said(t: Stage['t']): string | undefined {
    if (this.#names.size === 0) return undefined;
    const list = new Intl.ListFormat(t.locale);
    const others = (more: number): readonly string[] =>
      more > 0 ? [t('look.parquet.others', { count: more, many: decimal(t.locale, more, 0) })] : [];
    const all = [...this.#names.values()];
    const told = all.slice(0, MOST_NAMED).map(({ why, name, names }) => {
      const some = [...names.slice(0, MOST_NAMED), ...others(names.length - MOST_NAMED)];
      return t(`look.parquet.why.${why}`, { name, names: list.format(some) });
    });
    const rest = all.slice(MOST_NAMED).reduce((sum, { names }) => sum + names.length, 0);
    return t('look.parquet.absent', { what: [...told, ...others(rest)].join('; ') });
  }
}

const NOWHERE = { why: 'broken', type: undefined, codec: -1 } as const;

const readableIn = ({ groups }: Footer, columns: readonly Column[]) => {
  const absent = new Absent();
  const codecs = new Set(groups.flatMap(({ chunks }) => chunks.map(({ codec }) => codec)));
  const unread = new Set([...codecs].filter((codec) => !isUnpacked(codec)));
  const readable = columns.filter(({ name, at, flat }) => {
    if (flat === undefined) {
      absent.add(name, 'nested');
      return false;
    }
    const chunks = groups.map((group) => group.chunks[at] ?? NOWHERE);
    // What is there has to be of the kind that its column is.
    const wrong = chunks.find(({ why, type }) => why !== undefined || type !== flat.physical);
    const other = chunks.find(({ codec }) => unread.has(codec));
    if (wrong !== undefined) absent.add(name, wrong.why ?? 'broken');
    else if (other !== undefined) absent.add(name, 'packing', codecOf(other.codec));
    else return true;
    return false;
  });
  return { absent, readable };
};

/** As many of the first groups as are small together, and some rows of larger ones. */
const planFor = ({ rows, groups }: Footer, columns: readonly Column[]) => {
  let [bytes, whole] = [0, 0];
  for (const group of groups) {
    bytes += columns.reduce((sum, { at }) => sum + (group.chunks[at]?.size ?? 0), 0);
    if (bytes > MOST_WHOLE) break;
    whole += group.rows;
  }
  const most = Math.min(MOST_ROWS, Math.floor(MOST_CELLS / Math.max(1, columns.length)));
  const size = Math.min(rows, most, Math.max(whole, LEAST_ROWS));
  return { size, step: size <= whole ? WHOLE_STEP : STEP };
};

const readRows = async (
  stage: Stage,
  footer: Footer,
  columns: readonly Column[],
): Promise<Table> => {
  const { source, t } = stage;
  const { absent, readable } = readableIn(footer, columns);
  const read = readable.slice(0, MOST_COLUMNS);
  const { size: planned, step } = planFor(footer, read);
  const reach = new Reach(source, stage, step);
  const strips = new Map(
    read.flatMap((column) => (column.flat ? [[column, new Strip(t, column.flat)] as const] : [])),
  );
  let left = planned;
  let failure: unknown;
  for (const { rows, chunks } of footer.groups) {
    const some = Math.min(rows, left);
    if (!reach.hasRoom()) break;
    for (const [column, strip] of some > 0 ? strips : []) {
      const chunk = chunks[column.at];
      try {
        if (chunk !== undefined) await strip.add(reach, chunk, some, rows);
      } catch (error) {
        const { reason, vars } = toldIn(error);
        // The line is gone, or the file is another one: then there is nothing of any column.
        if (!WHYS.has(reason)) throw error;
        absent.add(column.name, reason as Why, reason === 'encoded' ? vars?.name : '');
        strips.delete(column);
        failure = error;
      }
    }
    left -= some;
  }
  if (strips.size === 0) throw failure;
  const size = planned - left;
  // Those behind the last one that is shown are only counted, by their names, as with other tables. When
  // it is not the last one there they would be taken for some that are shown.
  const isFull = strips.size === MOST_COLUMNS;
  const beyond = readable.slice(MOST_COLUMNS).map(({ name }) => name);
  if (!isFull) for (const name of beyond) absent.add(name, 'tooMany');
  const isCut = size < footer.rows;
  const many = (count: number): string => decimal(t.locale, count, 0);
  const first = isCut && t('look.parquet.first', { all: many(footer.rows), shown: many(size) });
  const note = [first, absent.said(t)].filter(Boolean).join(' ');
  return {
    columns: [...[...strips.keys()].map(({ name }) => name), ...(isFull ? beyond : [])],
    size,
    more: isCut,
    ...(note !== '' && { note }),
    rows: async (from, to) => {
      const cells = [...strips.values()].map((strip) => strip.cells(from, to));
      return Array.from({ length: to - from }, (_, row) => cells.map((one) => one[row] ?? NOTHING));
    },
  };
};

/** Each with its type, and how it lies in the file. */
const listOf = (
  t: Stage['t'],
  { rows, groups }: Footer,
  columns: readonly Column[],
  note?: string,
): Table => {
  const cells = columns.map(({ name, type, at }, nth): readonly Cell[] => {
    // What stands in a list or a map has parts of its own.
    const parts = groups.flatMap(({ chunks }) => chunks.slice(at, columns[nth + 1]?.at));
    const isKnown = parts.every(({ why }) => why !== 'broken');
    const size = parts.reduce((sum, part) => sum + part.size, 0);
    const codecs = new Set(parts.map(({ codec }) => codecOf(codec)));
    return [
      ...[{ text: name }, { text: type }, { text: [...codecs].filter(Boolean).join(', ') }],
      { text: isKnown ? sizeOf(t.locale, size) : '', is: 'number' },
    ];
  });
  const holds = t('look.parquet.holds', {
    rows: t('look.grid.rows', { count: rows, many: decimal(t.locale, rows, 0) }),
  });
  return {
    columns: (['column', 'type', 'packed', 'size'] as const).map((name) =>
      t(`look.parquet.${name}`),
    ),
    size: cells.length,
    more: false,
    note: [holds, note].filter(Boolean).join(' '),
    rows: async (from, to) => cells.slice(from, to),
  };
};

export const parquetBook = async (stage: Stage): Promise<Book> => {
  const { t } = stage;
  const footer = await footIn(stage);
  const columns = columnsOf(footer.elements);
  if (columns.length * footer.groups.length > MOST_PARTS) throw because('tooLong');
  const { absent, readable } = readableIn(footer, columns);
  const list = { name: t('look.parquet.columns'), open: async () => listOf(t, footer, columns) };
  if (readable.length === 0) {
    return [{ ...list, open: async () => listOf(t, footer, columns, absent.said(t)) }];
  }
  let rows: Promise<Table> | undefined;
  const open = async (): Promise<Table> => {
    rows ??= readRows(stage, footer, columns);
    try {
      return await rows;
    } catch (error) {
      // Somebody can ask for it again.
      rows = undefined;
      throw error;
    }
  };
  return [{ name: t('look.parquet.rows'), open }, list];
};
