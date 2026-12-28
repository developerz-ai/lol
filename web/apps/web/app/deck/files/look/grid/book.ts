// Rows and columns, whoever has read them: a CSV file, a sheet of Excel, a table of a database. The
// readers know files and draw nothing; what is drawn here knows no file.
import { because } from '../errors';
import type { Hooks, Shown, Stage } from '../viewer';

export interface Cell {
  readonly text: string;
  /** Stands at the end of its column, as numbers are read; `none` is a value that is not there. */
  readonly is?: 'number' | 'none' | 'bytes';
}
export type Row = readonly Cell[];

export interface Table {
  /** What stands over each column. Every row has as many cells or fewer. */
  readonly columns: readonly string[];
  /** How many rows can be asked for. */
  readonly size: number;
  /** There are more in the file than can be asked for. */
  readonly more: boolean;
  /** Those from `from` to before `to`, both within `size`. What throws is said in place of the table. */
  rows(from: number, to: number): Promise<readonly Row[]>;
}

export interface Leaf {
  readonly name: string;
  /** Read when it is chosen, and again when it is chosen again. */
  open(): Promise<Table>;
}

/** Of one leaf no name is drawn. */
export type Book = readonly Leaf[];

/** `first`: the leaf that is open at the start. */
export const drawBook = async (
  _stage: Stage,
  _hooks: Hooks,
  _book: Book,
  _first = 0,
): Promise<Shown> => {
  throw because('broken');
};
