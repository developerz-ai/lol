// A Parquet file, opened as the page does it, for the tests of its reader.
import { expect } from '@ultimat3/testing';
import { INT32, int32, parquetOf, type Written } from '../../../packages/relay/dev/samples/parquet';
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
