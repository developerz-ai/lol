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
/** Columns that all lie at one place: `pages` is in the file once, and each is read from there. */
export const atOnePlace = (
  pages: Uint8Array,
  many: number,
  { groups = 1, codec = 0, type = INT32 } = {},
): Uint8Array => {
  const names = Array.from({ length: many }, (_, at) => leaf({ name: `c${at}`, type }, 0));
  const place = { 4: whole(codec), 7: large(pages.length), 9: large(4) };
  const chunk = struct({ 3: struct({ 1: whole(type), ...place }) });
  const group = struct({ 1: list(Array(many).fill(chunk)), 3: large(1) });
  return footed(
    pages,
    struct({ 2: list([branch('all', many), ...names]), 4: list(Array(groups).fill(group)) })[1],
  );
};
/** Before a page of whole numbers; `more`: what it says of itself besides. */
export const headOf = (count: number, more: Parameters<typeof struct>[0] = {}): Uint8Array => {
  const [size, data] = [whole(count * 4), struct({ 1: whole(count), 2: whole(0), ...more })];
  return struct({ 1: whole(0), 2: size, 3: size, 5: data })[1];
};
