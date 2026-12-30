// The cells of a sheet, whichever program wrote it.
import { count } from '../../../parts/format';
import { because } from '../errors';
import type { Cell, Row, Table } from '../grid/book';
import type { LookTranslator } from '../say';
import type { Still } from '../still';
import { Turns } from './xlsx/turns';

/** As many as Excel has, and LibreOffice: further out nothing can stand. */
export const [MOST_ROWS, MOST_COLUMNS] = [1_048_576, 16_384];
/**
 * With something in them, 12 bytes each and the texts. A sheet of 200,000 rows with 10 cells each, 86 MB
 * of XML, is read in some 2 seconds, and the page has its turn every 50 ms.
 */
export const MOST_CELLS = 3_000_000;
/** Rows that merged areas go through, and cells in them: some tenths of a second. */
const MOST_MERGED = 20_000_000;
/** Cells that are made before the clock is looked at. A pattern of the longest takes 0.1 ms to read. */
const AT_ONCE = 64;

/** Both counted from zero. */
export interface Place {
  readonly row: number;
  readonly column: number;
}

const nameOf = (column: number): string => {
  let name = '';
  for (let left = column + 1; left > 0; left = Math.floor((left - 1) / 26)) {
    name = String.fromCharCode(65 + ((left - 1) % 26)) + name;
  }
  return name;
};

const NOTHING: Cell = { text: '' };
const LOST: Cell = { text: '', is: 'none' };

/** In the number of a place: after 16 bits of the reader's and 14 for the column, that it is a text. */
const TEXT = 2 ** 30;
const columnIn = (place: number): number => (place >> 16) & 0x3fff;

/**
 * All cells of a sheet in the order they are read. Lists of numbers and no objects: of millions of
 * those a browser needs seconds just to look which are still in use.
 */
export class Cells {
  /** Numbers; of a text where it stands in `#words`, and below zero of one that is not there. */
  readonly #values = new Float64Array(MOST_CELLS);
  readonly #places = new Int32Array(MOST_CELLS);
  readonly #words: string[] = [''];
  #count = 0;
  /** Of each row where its cells begin and end. */
  readonly #from = new Uint32Array(MOST_ROWS);
  readonly #to = new Uint32Array(MOST_ROWS);
  /** Cells of rows that are read to their end. */
  #kept = 0;
  #merged = 0;
  /** There were more of them. */
  #more = false;
  /** Of these it is not known where they stand, and once there is a table, what stands in them. */
  lost = 0;
  /** Formulas whose result is not in the file. */
  unsolved = 0;

  /** `draw` makes a cell of what was added, with the number that the reader gave it. */
  constructor(
    private readonly still: Still,
    private readonly draw: (value: string | number, look: number) => Cell,
  ) {}

  /** In `many` columns that stand side by side, `look` in 16 bits. `undefined` is a text that is lost. */
  add(column: number, look: number, value: string | number | undefined, many = 1): void {
    if (this.#more || value === '') return;
    if (column >= MOST_COLUMNS) {
      this.lost += 1;
      return;
    }
    const isNumber = typeof value === 'number';
    const kept = isNumber ? value : value === undefined ? -1 : this.#words.push(value) - 1;
    for (let at = column; at < Math.min(column + many, MOST_COLUMNS); at += 1) {
      if (this.#count === MOST_CELLS) {
        // A row is there with all its cells or not at all.
        this.#count = this.#kept;
        this.#more = true;
        return;
      }
      this.#places[this.#count] = (isNumber ? 0 : TEXT) | (at << 16) | look;
      this.#values[this.#count] = kept;
      this.#count += 1;
    }
  }

  /**
   * What was added since the last one is this row, and `many` below each other; without a row nobody
   * knows where it stands.
   */
  end(row = Number.NaN, many = 1): void {
    if (this.#count === this.#kept) return;
    // Two rows of one number: the first one stays.
    if (this.#to[row] === 0) {
      this.#from.fill(this.#kept, row, row + many);
      this.#to.fill(this.#count, row, row + many);
      this.#kept = this.#count;
    } else {
      this.lost += this.#count - this.#kept;
      this.#count = this.#kept;
    }
  }

  #empty(at: number): void {
    this.#places[at] = TEXT | (columnIn(this.#places[at] ?? 0) << 16);
    this.#values[at] = 0;
  }

  /** All but the first of a merged area are covered by it. */
  cover(first: Place, last: Place): void {
    for (let row = first.row; row <= last.row; row += 1) {
      const to = this.#to[row] ?? 0;
      let at = this.#from[row] ?? 0;
      this.#merged += 1 + to - at;
      if (this.#merged > MOST_MERGED) throw because('tooLong');
      for (; at < to; at += 1) {
        const column = columnIn(this.#places[at] ?? 0);
        const isFirst = row === first.row && column === first.column;
        if (isFirst || column < first.column || column > last.column) continue;
        this.#empty(at);
      }
    }
  }

  /** Up to the last cell with something in it: a million rows can have a colour and nothing else. */
  table(t: LookTranslator): Table {
    let [size, width] = [0, 0];
    /** Of each column the last row that has a cell there, counted from 1. */
    const taken = new Uint32Array(MOST_COLUMNS);
    for (let row = 0; row < MOST_ROWS; row += 1) {
      const to = this.#to[row] ?? 0;
      // One that is repeated has the cells of the one above it.
      if (to > 0 && to === this.#to[row - 1]) {
        if (size === row) size += 1;
        continue;
      }
      for (let at = this.#from[row] ?? 0; at < to; at += 1) {
        const value = this.#valueAt(at);
        if (value === '') continue;
        const column = columnIn(this.#places[at] ?? 0);
        // Two cells of one name: the first one stays here as well.
        const isSecond = taken[column] === row + 1;
        if (value === undefined || isSecond) this.lost += 1;
        if (isSecond) this.#empty(at);
        taken[column] = row + 1;
        size = row + 1;
        width = Math.max(width, column + 1);
      }
    }
    const many = (cells: number) => ({ many: count(t.locale, cells) });
    const notes = [
      ...(this.lost > 0 ? [t('look.grid.unread', many(this.lost))] : []),
      ...(this.unsolved > 0 ? [t('look.grid.unsolved', many(this.unsolved))] : []),
    ];
    return {
      columns: Array.from({ length: width }, (_, column) => nameOf(column)),
      size,
      more: this.#more,
      ...(notes.length > 0 && { note: notes.join(' ') }),
      rows: (from, to) => this.#rows(from, to),
    };
  }

  #valueAt(at: number): string | number | undefined {
    const value = this.#values[at] ?? 0;
    return (this.#places[at] ?? 0) & TEXT ? this.#words[value] : value;
  }

  async #rows(first: number, end: number): Promise<readonly Row[]> {
    const turns = new Turns(this.still);
    const rows: Row[] = [];
    for (let row = first; row < end; row += 1) {
      const cells: Cell[] = [];
      const to = this.#to[row] ?? 0;
      for (let at = this.#from[row] ?? 0; at < to; at += 1) {
        if (at % AT_ONCE === 0 && turns.isDue) await turns.take();
        const value = this.#valueAt(at);
        if (value === '') continue;
        const place = this.#places[at] ?? 0;
        while (cells.length < columnIn(place)) cells.push(NOTHING);
        cells[columnIn(place)] = value === undefined ? LOST : this.draw(value, place & 0xffff);
      }
      rows.push(cells);
    }
    return rows;
  }
}
