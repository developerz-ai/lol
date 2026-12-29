// The sheets of an OpenDocument file as tables, as LibreOffice writes it: a zip of XML with all sheets
// in one part. https://docs.oasis-open.org/office/OpenDocument/v1.3/os/part3-schema/
// A cell has its value, and beside it the words that its program has shown for it: a date, a share or
// an amount as the file wants it. Those are shown. Remarks, drawings, colours and widths are left out,
// and rows and columns that are hidden are there like the others.
import { because } from '../errors';
import type { Book, Cell, Table } from '../grid/book';
import type { Still } from '../still';
import type { Stage } from '../viewer';
import type { Zip } from '../zip';
import { Cells, MOST_ROWS } from './cells';
import { MOST_SHEETS, partsOf } from './parts';
import { general } from './xlsx/format';
import { shown } from './xlsx/words';
import { type End, MOST_LETTERS, readXml, type Tag } from './xlsx/xml';

/** Of all sheets, unpacked. They stay in memory as long as the file is open. */
const MOST_CONTENT = 160 * 1024 * 1024;
const MOST_MANIFEST = 16 * 1024 * 1024;
/** Letters that a sheet has beyond those that are written there: of blanks only the number is. */
const MOST_BLANKS = 32 * 1024 * 1024;

const CONTENT = 'content.xml';
const MANIFEST = 'META-INF/manifest.xml';

interface Sheet {
  readonly name: string;
  readonly isHidden: boolean;
  /** Where it stands in the part that has them all. */
  readonly from: number;
  readonly to: number;
}

const isLocked = async (manifest: string, still: Still): Promise<boolean> => {
  let isSo = false;
  await readXml(manifest, still, (tag) => {
    isSo ||= tag.name === 'encryption-data';
  });
  return isSo;
};

const sheetsOf = async (content: string, still: Still): Promise<readonly Sheet[]> => {
  const sheets: Sheet[] = [];
  /** Looks of a sheet that keep it out of sight. */
  const hidden = new Set<string | undefined>();
  let look: string | undefined;
  /** A cell can have a table in it as well. */
  let deep = 0;
  let isInside = false;
  let begun = { name: '', isHidden: false, from: 0 };
  const begins = (tag: Tag): void => {
    if (tag.name === 'spreadsheet') isInside = true;
    else if (tag.name === 'style') look = tag.said(':name');
    else if (tag.name === 'table-properties' && tag.said(':display') === 'false') hidden.add(look);
    if (!isInside || tag.name !== 'table') return;
    if (deep === 0) {
      const isHidden = hidden.has(tag.said(':style-name') ?? '');
      begun = { name: shown(tag.said(':name') ?? ''), isHidden, from: tag.start };
    }
    deep += 1;
  };
  const ends = ({ name, at }: End): void => {
    if (!isInside || name !== 'table') return;
    deep -= 1;
    if (deep > 0) return;
    if (sheets.length === MOST_SHEETS) throw because('tooLong');
    sheets.push({ ...begun, to: at });
  };
  await readXml(content, still, begins, ends);
  return sheets;
};

/** Where the value of a cell stands, by its kind. */
const VALUES: Readonly<Record<string, string>> = {
  float: ':value',
  percentage: ':value',
  currency: ':value',
  date: ':date-value',
  time: ':time-value',
  boolean: ':boolean-value',
  string: ':string-value',
};
const [WORDS, NUMBER] = [0, 1];
const drawn = (value: string | number, look: number): Cell =>
  look === NUMBER ? { text: String(value), is: 'number' } : { text: String(value) };

interface Value {
  readonly kind: string;
  readonly said: string;
  readonly currency: string | undefined;
}

/** For a file of a program that writes no words. */
const wordsOf = ({ kind, said, currency = '' }: Value): string => {
  const number = Number(said);
  if (kind === 'date') return said.replace('T', ' ');
  if (kind === 'boolean') return said.toUpperCase();
  if (kind === 'time') return said.replace(/^PT(\d+)H(\d+)M([\d.]+)S$/, '$1:$2:$3');
  if (kind === 'string' || said === '' || !Number.isFinite(number)) return said;
  return kind === 'percentage'
    ? `${general(number * 100)}%`
    : `${general(number)} ${currency}`.trim();
};

/** In a paragraph, and none of its words: a remark, how a word is to be read aloud, a drawing. */
const ASIDE: ReadonlySet<string> = new Set(['annotation', 'note', 'ruby-text', 'frame']);

/** How often a row, a cell or a blank stands there: what is no such number is once. */
const timesIn = (tag: Tag, name: string): number =>
  Math.min(MOST_ROWS, Math.max(1, Math.floor(Number(tag.said(`:${name}`)) || 1)));

const readSheet = async (part: string, { still, t }: Stage): Promise<Table> => {
  const cells = new Cells(still, drawn);
  let [row, rows, column, columns] = [0, 1, 0, 1];
  /** Elements that are open in a cell, one in the other: it is 1 itself, its paragraphs are 2. */
  let deep = 0;
  /** At this depth something begins that is none of its words. */
  let aside = 0;
  let paragraphs = 0;
  let words = '';
  /** Of all cells. */
  let letters = 0;
  let value: Value | undefined;
  let isFormula = false;
  /** What is behind the last letter that is shown is not kept. */
  const add = (more: string): void => {
    if (words.length > MOST_LETTERS) return;
    words += more;
    letters += more.length;
    if (letters > part.length + MOST_BLANKS) throw because('tooLong');
  };
  const addWords = (tag: Tag | End): void => add(tag.words().replace(/[ \t\r\n]+/g, ' '));

  const within = (tag: Tag): void => {
    deep += 1;
    if (aside > 0) return;
    if (deep === 2 ? tag.name !== 'p' : ASIDE.has(tag.name)) {
      aside = deep;
      return;
    }
    if (deep === 2) paragraphs += 1;
    if ((deep === 2 && paragraphs > 1) || tag.name === 'line-break') add('\n');
    else if (tag.name === 'tab') add('\t');
    else if (tag.name === 's') add(' '.repeat(Math.min(timesIn(tag, 'c'), MOST_LETTERS)));
    addWords(tag);
  };
  const begins = (tag: Tag): void => {
    if (deep > 0) within(tag);
    else if (tag.name === 'table-row') {
      rows = timesIn(tag, 'number-rows-repeated');
      column = 0;
    } else if (tag.name === 'table-cell' || tag.name === 'covered-table-cell') {
      // One that another lies over has nothing to say.
      [deep, aside] = [1, tag.name === 'table-cell' ? 0 : 1];
      [paragraphs, words] = [0, ''];
      columns = timesIn(tag, 'number-columns-repeated');
      isFormula = tag.said(':formula') !== undefined;
      const kind = tag.said(':value-type') ?? '';
      const place = Object.hasOwn(VALUES, kind) ? VALUES[kind] : undefined;
      value =
        place === undefined
          ? undefined
          : { kind, said: tag.said(place) ?? '', currency: tag.said(':currency') };
    }
  };
  const endCell = (): void => {
    if (aside === 0) {
      if (isFormula && value === undefined && words === '') cells.unsolved += 1;
      const look = ['string', 'boolean', undefined].includes(value?.kind) ? WORDS : NUMBER;
      cells.add(column, look, shown(words || (value === undefined ? '' : wordsOf(value))), columns);
    }
    column += columns;
  };
  const ends = (tag: End): void => {
    if (deep === 0) {
      if (tag.name !== 'table-row') return;
      cells.end(row, rows);
      row += rows;
      return;
    }
    if (aside === deep && deep > 1) aside = 0;
    deep -= 1;
    if (deep === 0) endCell();
    // What of a paragraph stands behind something in it.
    else if (deep > 1 && aside === 0) addWords(tag);
  };
  await readXml(part, still, begins, ends);
  return cells.table(t);
};

export const odsBook = async (stage: Stage, zip: Zip): Promise<Book> => {
  const { still, t } = stage;
  const read = partsOf(zip, still, (name) => name);
  const hasManifest = zip.entries.some(({ name }) => name === MANIFEST);
  if (hasManifest && (await isLocked(await read(MANIFEST, MOST_MANIFEST), still))) {
    throw because('locked');
  }
  const content = await read(CONTENT, MOST_CONTENT);
  const sheets = await sheetsOf(content, still);
  if (sheets.length === 0) throw because('broken');
  // Hidden ones often hold what the others are made of: they are there, after all that are not.
  return sheets
    .toSorted((one, other) => Number(one.isHidden) - Number(other.isHidden))
    .map(({ name, isHidden, from, to }) => ({
      name: isHidden ? t('look.grid.hidden', { name }) : name,
      open: () => readSheet(content.slice(from, to), stage),
    }));
};
