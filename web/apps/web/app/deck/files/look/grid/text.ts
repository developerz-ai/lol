// The text of a cell. One can hold megabytes, and a browser needs seconds to lay those out: so what
// is put on the page is cut, and says so.
import { asSeen } from '../../../parts/from-relay';
import type { Cell } from './book';

/** In its row: more than the widest column shows. */
const MOST_IN_ROW = 300;
/** Under the rows, where it is read. */
export const MOST_READ = 10_000;

/** Its first `most` letters. One that is written as two is not cut in its middle. */
export const cut = (text: string, most: number): string =>
  text.length <= most ? text : text.slice(0, most).replace(/[\ud800-\udbff]$/, '');

/** On one line, for a row or the head of a column. `isCut`: there is more than this text. */
export const brief = (text: string, isCut = false): string =>
  text.length <= MOST_IN_ROW && !isCut ? asSeen(text) : `${asSeen(cut(text, MOST_IN_ROW))}…`;

/** What stands for a cell: a value that is not there has a word, or it would look like an empty text. */
export const wordsOf = (cell: Cell | undefined, none: string): string => {
  if (cell === undefined) return '';
  return cell.is === 'none' && cell.text === '' ? none : cell.text;
};
