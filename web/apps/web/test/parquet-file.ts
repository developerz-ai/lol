// A Parquet file, opened as the page does it, for the tests of its reader.
import { expect } from '@ultimat3/testing';
import {
  branch,
  INT32,
  int32,
  large,
  leaf,
  list,
  parquetOf,
  struct,
  type Written,
  whole,
} from '../../../packages/relay/dev/samples/parquet';
import { toldIn } from '../app/deck/files/look/errors';
import type { Book, Table } from '../app/deck/files/look/grid/book';
import { parquetBook } from '../app/deck/files/look/table/parquet';
import { aStage } from '../app/deck/files/look/testing/file';

export const stageOf = (file: Uint8Array) => aStage('/a.parquet', { '/a.parquet': file });
export const bookOf = (file: Uint8Array): Promise<Book> => parquetBook(stageOf(file).stage);
export const leafOf = async (file: Uint8Array, name: string): Promise<Table> => {
  const leaf = (await bookOf(file)).find((one) => one.name === name);
  return leaf === undefined ? expect.unreachable(`it has ${name}`) : leaf.open();
};
export const rowsOf = async (table: Table, from = 0, to = table.size): Promise<string[][]> =>
  (await table.rows(from, to)).map((row) => row.map((cell) => cell.text));
export const why = (work: Promise<unknown>) =>
  work.then(
    () => 'it was read',
    (error: Error & { code?: string }) =>
      error.code === 'X_LOL_NOT_SHOWN' ? toldIn(error).reason : String(error),
  );
/** The cells of one column, and what is said over them. */
export const column = async (one: Omit<Written, 'name'>, per?: number) => {
  const table = await leafOf(parquetOf([{ name: 'a', ...one }], per ? { per } : {}), 'Rows');
  return (await table.rows(0, table.size)).flat();
};
export const number = (words: string) => ({ text: words, is: 'number' as const });
export const NONE = { is: 'none' as const, text: 'NULL' };

/** A column with one row. */
export const one = (name: string, more: Partial<Written> = {}): Written => ({
  ...{ name, type: INT32, values: [int32(1)] },
  ...more,
});

/** A file with nothing but this and what its foot says. */
export const footed = (inside: Uint8Array, foot: Uint8Array): Uint8Array => {
  const sign = new TextEncoder().encode('PAR1');
  return Uint8Array.from(Buffer.concat([sign, inside, foot, int32(foot.length), sign]));
};
type Fields = Parameters<typeof struct>[0];
interface How {
  readonly groups?: number;
  readonly codec?: number;
  readonly type?: number;
  readonly rows?: number;
  /** More of the schema; of what the foot says of the values; and of where they are. */
  readonly as?: Fields;
  readonly place?: Fields;
  readonly chunk?: Fields;
}
/** Columns that all lie at one place: `pages` is in the file once, and each is read from there. */
export const atOnePlace = (
  pages: Uint8Array,
  many: number,
  { groups = 1, codec = 0, type = INT32, rows = 1, as = {}, place = {}, chunk = {} }: How = {},
): Uint8Array => {
  const names = Array.from({ length: many }, (_, at) => leaf({ name: `c${at}`, type, as }, 0));
  const found = { 4: whole(codec), 7: large(pages.length), 9: large(4), ...place };
  const one = struct({ 3: struct({ 1: whole(type), ...found }), ...chunk });
  const group = struct({ 1: list(Array(many).fill(one)), 3: large(rows) });
  return footed(
    pages,
    struct({ 2: list([branch('all', many), ...names]), 4: list(Array(groups).fill(group)) })[1],
  );
};
/** Before a page of whole numbers; `more`: what it says of itself besides. */
export const headOf = (count: number, more: Fields = {}): Uint8Array => {
  const [size, data] = [
    whole(count * 4),
    struct({ 1: whole(count), 2: whole(0), 3: whole(3), ...more }),
  ];
  return struct({ 1: whole(0), 2: size, 3: size, 5: data })[1];
};
