// One table of a SQLite file, for the grid.
import { asSeen } from '../../../parts/from-relay';
import type { Cell, Table } from '../grid/book';
import type { LookTranslator } from '../say';
import { cellOf, cellOfSql, isSql } from './cells';
import type { Column, Created } from './create';
import type { Pages } from './pages';
import { type Far, type Field, MOST_BYTES, type Row, recordsOf, widestOf } from './record';
import { type Rows, rowsOf } from './tree';

/** The grid shows as many letters of a text. */
const MOST_TEXT = 10_000;
/** What stands behind it in its row is not read: the way there leads through all that is before. */
const MOST_ROW = 64 * 1024;
/** Looked through together. */
const STEP = 1000;

/** Names for the values of a table whose columns are not known. */
const numbered = async (pages: Pages, rows: Rows): Promise<Table['columns']> => {
  let widest = 0;
  for (let from = 0; from < rows.size; from += STEP) {
    const some = await rows.read(from, Math.min(rows.size, from + STEP));
    widest = Math.max(widest, await widestOf(pages, some));
  }
  return Array.from({ length: widest }, (_, at) => String(at + 1));
};

const real = (field: Field | Far): Field | Far =>
  field !== 'far' && typeof field.value === 'bigint'
    ? { ...field, value: Number(field.value) }
    : field;

/** What stands there in a row that has nothing for this column. */
const without = (t: LookTranslator, { made, missing }: Column): Cell => {
  if (made !== undefined) return cellOfSql(made);
  if (isSql(missing)) return cellOfSql(missing, 'DEFAULT ');
  if (!(missing instanceof Uint8Array)) return cellOf(t, { value: missing, size: 0, isCut: false });
  const { length: size } = missing;
  return cellOf(t, { value: missing.slice(0, MOST_BYTES), size, isCut: size > MOST_BYTES });
};

const keyOf = (t: LookTranslator, { key }: Row): Cell =>
  cellOf(t, { value: key ?? null, size: 8, isCut: false });

export interface TableInput {
  readonly t: LookTranslator;
  readonly pages: Pages;
  /** Its first page. */
  readonly root: number;
  readonly note: string | undefined;
}

/** `created`: `undefined` when nobody knows what its columns are. */
export const tableOf = async (
  { t, pages, root, note }: TableInput,
  created: Created | undefined,
): Promise<Table> => {
  const rows = await rowsOf(pages, root);
  const isKnown = created !== undefined && created.isKeyed === rows.isKeyed;
  const names = isKnown
    ? created.columns.map(({ name }) => asSeen(name))
    : await numbered(pages, rows);
  const places = new Map(isKnown ? created.stored.map((column, at) => [column, at]) : []);
  // Once for all rows: a text that is said once in the file can be a long one.
  const others = isKnown ? created.columns.map((column) => without(t, column)) : [];

  const drawn = (row: Row): readonly Cell[] => {
    if (!isKnown) {
      const cells = row.fields.map((field) => cellOf(t, field));
      return rows.isKeyed ? cells : [keyOf(t, row), ...cells];
    }
    return others.map((other, at) => {
      if (at === created.key) return keyOf(t, row);
      const field = row.fields[places.get(at) ?? -1];
      if (field === undefined) return other;
      return cellOf(t, created.columns[at]?.isReal === true ? real(field) : field);
    });
  };
  return {
    // Where a column is the number of the row, its value is not among the others.
    columns: isKnown || rows.isKeyed ? names : ['rowid', ...names],
    size: rows.size,
    more: rows.more,
    ...(note !== undefined && { note }),
    rows: async (from, to) => {
      const some = await rows.read(from, Math.min(to, rows.size));
      return (await recordsOf(pages, some, { text: MOST_TEXT, row: MOST_ROW })).map(drawn);
    },
  };
};
