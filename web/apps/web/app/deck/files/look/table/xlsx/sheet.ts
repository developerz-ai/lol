// The cells of one sheet. ECMA-376 part 1, 18.3:
// https://ecma-international.org/publications-and-standards/standards/ecma-376/
import { count } from '../../../../parts/format';
import { because } from '../../errors';
import type { Cell, Row, Table } from '../../grid/book';
import type { LookTranslator } from '../../say';
import type { Still } from '../../still';
import { daysOf } from './date';
import { general } from './format';
import { Turns } from './turns';
import { type Look, MOST_LOOKS, seen } from './words';
import { readXml, type Tag } from './xml';

/** As many as Excel has: further out nothing can stand. */
const [MOST_ROWS, MOST_COLUMNS] = [1_048_576, 16_384];
/**
 * With something in them, 12 bytes each and the texts. A sheet of 200,000 rows with 10 cells each, 86 MB
 * of XML, is read in some 2 seconds, and the page has its turn every 50 ms.
 */
export const MOST_CELLS = 3_000_000;
/** No program has a number so large, and with fewer digits it could be more than a browser counts to. */
const MOST_NUMBER = 1e308;
/** Rows that merged areas go through, and cells in them: some tenths of a second. */
const MOST_MERGED = 20_000_000;
/** Cells that are made before the clock is looked at. A pattern of the longest takes 0.1 ms to read. */
const AT_ONCE = 64;

export interface Shared {
  /** As they are shown. */
  readonly texts: readonly string[];
  readonly looks: readonly Look[];
  readonly is1904: boolean;
  readonly still: Still;
  readonly t: LookTranslator;
}

interface Place {
  readonly row: number;
  readonly column: number;
}

/** `B7`, both counted from zero. `undefined`: no cell can stand there. */
const placeOf = (name: string): Place | undefined => {
  let [at, column, row] = [0, 0, 0];
  for (; at < 3; at += 1) {
    const letter = name.charCodeAt(at) & ~32;
    if (!(letter >= 65 && letter <= 90)) break;
    column = column * 26 + letter - 64;
  }
  for (; at < name.length; at += 1) {
    const digit = name.charCodeAt(at) - 48;
    row = digit >= 0 && digit <= 9 ? row * 10 + digit : Number.NaN;
  }
  const isThere = column >= 1 && column <= MOST_COLUMNS && row >= 1 && row <= MOST_ROWS;
  return isThere ? { row: row - 1, column: column - 1 } : undefined;
};

const nameOf = (column: number): string => {
  let name = '';
  for (let left = column + 1; left > 0; left = Math.floor((left - 1) / 26)) {
    name = String.fromCharCode(65 + ((left - 1) % 26)) + name;
  }
  return name;
};

const NOTHING: Cell = { text: '' };

/** In the number of a place: after 16 bits for the look and 14 for the column, that it is a text. */
const TEXT = 2 ** 30;
const columnIn = (place: number): number => (place >> 16) & 0x3fff;

/**
 * All cells of a sheet in the order they are read. Lists of numbers and no objects: of millions of
 * those a browser needs seconds just to look which are still in use.
 */
class Cells {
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

  constructor(private readonly shared: Shared) {}

  add(column: number, look: number, value: string | number | undefined): void {
    if (this.#more || value === '') return;
    if (column >= MOST_COLUMNS) {
      this.lost += 1;
      return;
    }
    if (this.#count === MOST_CELLS) {
      // A row is there with all its cells or not at all.
      this.#count = this.#kept;
      this.#more = true;
      return;
    }
    const isNumber = typeof value === 'number';
    const known = this.shared.looks[look] === undefined ? MOST_LOOKS : look;
    this.#places[this.#count] = (isNumber ? 0 : TEXT) | (column << 16) | known;
    if (isNumber) this.#values[this.#count] = value;
    else this.#values[this.#count] = value === undefined ? -1 : this.#words.push(value) - 1;
    this.#count += 1;
  }

  /** What was added since the last one is this row; without one nobody knows where it stands. */
  end(row = Number.NaN): void {
    if (this.#count === this.#kept) return;
    // Two rows of one number: the first one stays.
    if (this.#to[row] === 0) {
      this.#from[row] = this.#kept;
      this.#to[row] = this.#count;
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
  table(): Table {
    let [size, width] = [0, 0];
    /** Of each column the last row that has a cell there, counted from 1. */
    const taken = new Uint32Array(MOST_COLUMNS);
    for (let row = 0; row < MOST_ROWS; row += 1) {
      const to = this.#to[row] ?? 0;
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
    return {
      columns: Array.from({ length: width }, (_, column) => nameOf(column)),
      size,
      more: this.#more,
      rows: (from, to) => this.#rows(from, to),
    };
  }

  #valueAt(at: number): string | number | undefined {
    const value = this.#values[at] ?? 0;
    return (this.#places[at] ?? 0) & TEXT ? this.#words[value] : value;
  }

  async #rows(first: number, end: number): Promise<readonly Row[]> {
    const turns = new Turns(this.shared.still);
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
        cells[columnIn(place)] = this.#cell(value, place & 0xffff);
      }
      rows.push(cells);
    }
    return rows;
  }

  #cell(value: string | number | undefined, look: number): Cell {
    if (value === undefined) return { text: '', is: 'none' };
    if (typeof value === 'string') return { text: value };
    const format = this.shared.looks[look]?.();
    if (format?.isText) return { text: general(value) };
    return { text: seen(format?.show(value) ?? general(value)), is: 'number' };
  }
}

/**
 * What stands in a cell of this type, as it is kept: how a number is shown is not known here.
 * `undefined`: it names a text that is not in the file.
 */
const keptOf = (
  type: string | undefined,
  said: string,
  look: number,
  { texts, looks, is1904 }: Shared,
): string | number | undefined => {
  if (said.trim() === '') return ['str', 'inlineStr'].includes(type ?? '') ? seen(said) : '';
  switch (type) {
    case undefined:
    case 'n': {
      const number = Number(said);
      return Math.abs(number) < MOST_NUMBER ? number : seen(said);
    }
    case 's':
      return texts[Number(said)];
    case 'b':
      return ['1', 'true'].includes(said) ? 'TRUE' : 'FALSE';
    case 'd':
      return (looks[look]?.().isDate ? daysOf(said, is1904) : undefined) ?? seen(said);
    default:
      return seen(said);
  }
};

export const readSheet = async (part: string, shared: Shared): Promise<Table> => {
  const cells = new Cells(shared);
  let [row, column, look] = [-1, -1, 0];
  /** What it says itself, or its first cell that says one: the others are held to it. */
  let isRowSaid = false;
  let type: string | undefined;
  let said = '';
  let isAloud = false;
  let isFormula = false;
  let unsolved = 0;

  const begins = (tag: Tag): void => {
    switch (tag.name) {
      case 'row':
        // What stood in none is not of this one.
        cells.end();
        // Without a number it is the next one, and so is a cell.
        isRowSaid = tag.said('r') !== undefined;
        row = Number(tag.said('r') ?? row + 2) - 1;
        column = -1;
        break;
      case 'c': {
        const name = tag.said('r');
        const place = name === undefined ? { row, column: column + 1 } : placeOf(name);
        if (name !== undefined && place !== undefined && !isRowSaid) {
          row = place.row;
          isRowSaid = true;
        }
        // One that can stand nowhere, or says another row, is counted beyond the last column.
        column = place?.row === row ? place.column : MOST_COLUMNS;
        look = Number(tag.said('s') ?? 0);
        type = tag.said('t');
        said = '';
        isFormula = false;
        break;
      }
      case 'f':
        isFormula = true;
        break;
      case 'v':
        said = tag.words();
        break;
      case 'rPh':
        isAloud = true;
        break;
      case 't':
        if (!isAloud) said += tag.words();
        break;
      case 'mergeCell': {
        const [first, last = first] = (tag.said('ref') ?? '').split(':').map(placeOf);
        if (first !== undefined && last !== undefined) cells.cover(first, last);
      }
    }
  };
  const ends = ({ name }: Pick<Tag, 'name'>): void => {
    if (name === 'rPh') isAloud = false;
    else if (name === 'row') cells.end(row);
    else if (name === 'c') {
      // Of one that was worked out and gave no letter it is said that it is a text.
      if (isFormula && said === '' && type !== 'str') unsolved += 1;
      cells.add(column, look, keptOf(type, said, look, shared));
    }
  };
  const { still, t } = shared;
  await readXml(part, still, begins, ends);
  cells.end();
  const table = cells.table();
  const many = (cellsOf: number) => ({ many: count(t.locale, cellsOf) });
  const notes = [
    ...(cells.lost > 0 ? [t('look.grid.unread', many(cells.lost))] : []),
    ...(unsolved > 0 ? [t('look.grid.unsolved', many(unsolved))] : []),
  ];
  return notes.length === 0 ? table : { ...table, note: notes.join(' ') };
};
