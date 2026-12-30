// The cells of one sheet. ECMA-376 part 1, 18.3:
// https://ecma-international.org/publications-and-standards/standards/ecma-376/
import type { Cell, Table } from '../../grid/book';
import type { LookTranslator } from '../../say';
import type { Still } from '../../still';
import { Cells, MOST_COLUMNS, MOST_ROWS, type Place } from '../cells';
import { daysOf } from './date';
import { general } from './format';
import { type Look, MOST_LOOKS, seen } from './words';
import { readXml, type Tag } from './xml';

/** No program has a number so large, and with fewer digits it could be more than a browser counts to. */
const MOST_NUMBER = 1e308;

export interface Shared {
  /** As they are shown. */
  readonly texts: readonly string[];
  readonly looks: readonly Look[];
  readonly is1904: boolean;
  readonly still: Still;
  readonly t: LookTranslator;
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

const drawnBy =
  (looks: readonly Look[]) =>
  (value: string | number, look: number): Cell => {
    if (typeof value === 'string') return { text: value };
    const format = looks[look]?.();
    if (format?.isText) return { text: general(value) };
    return { text: seen(format?.show(value) ?? general(value)), is: 'number' };
  };

export const readSheet = async (part: string, shared: Shared): Promise<Table> => {
  const cells = new Cells(shared.still, drawnBy(shared.looks));
  let [row, column, look] = [-1, -1, 0];
  /** What it says itself, or its first cell that says one: the others are held to it. */
  let isRowSaid = false;
  let type: string | undefined;
  let said = '';
  let isAloud = false;
  let isFormula = false;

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
        // One that is not in the list is none.
        if (shared.looks[look] === undefined) look = MOST_LOOKS;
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
      if (isFormula && said === '' && type !== 'str') cells.unsolved += 1;
      cells.add(column, look, keptOf(type, said, look, shared));
    }
  };
  const { still, t } = shared;
  await readXml(part, still, begins, ends);
  cells.end();
  return cells.table(t);
};
