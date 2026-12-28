// A CSV or TSV file as a table: RFC 4180 (https://www.rfc-editor.org/rfc/rfc4180) as the world writes
// it. Such a file does not say how it is written, so its letters, the sign between its cells and
// whether it has a head are judged here. Where its rows begin is found in its bytes, once; the cells
// of a row are made when somebody looks at it.
import { because } from '../errors';
import type { Book, Cell, Row, Table } from '../grid/book';
import type { Bytes } from '../source';
import type { Stage } from '../viewer';

/**
 * Of a longer file its beginning is shown. On a line of 20 Mbit/s, which the terminals use as well,
 * this much is on its way for some 8 seconds; all of a log of 100 MB would be for a minute.
 */
const MOST = 16 * 1024 * 1024;
/** Read at once: after each it is said how far it is, and a closed window ends it. */
const PIECE = 1024 * 1024;
/** Looked through before the page has a turn: 16 MB take 70 to 100 ms in all, 250 at worst. */
const STEP = 2 * 1024 * 1024;
/** As many as Excel has. Beyond them a scroll bar cannot tell one row from the next. */
const MOST_ROWS = 2 ** 20;
/** As many as Excel has: a line with more is no row of a table. */
const MOST_COLUMNS = 2 ** 14;
/** A quote that is open for longer was none: without this, one that is never closed hides the rest. */
const MOST_QUOTED = 1024 * 1024;
/** What the sign between cells is judged by. */
const SAMPLE = 32 * 1024;
/** Whether the first row is a head is judged by so many rows, or fewer where they are wide. */
const JUDGED_ROWS = 100;
const JUDGED_CELLS = 10_000;

const [TAB, LF, CR, BLANK, QUOTE] = [9, 10, 13, 32, 34];
/**
 * The first of them stand between cells more than in them. So where two come out as even, as in
 * `1,5;2,5`, it is the one that stands first here.
 */
const SIGNS = [...'\t;|,'].map((sign) => sign.charCodeAt(0));
const COMMA = 44;

/** How the cells of a file are found. */
interface Way {
  /** For each byte whether a cell ends before it. */
  readonly ends: Uint8Array;
  /** The file goes on behind the last byte. */
  readonly isCut: boolean;
  /** Where the first quote stands that was read as none. */
  loose: number;
}

const wayOf = (signs: readonly number[], isCut = false): Way => {
  const ends = new Uint8Array(256);
  for (const byte of [LF, CR, ...signs]) ends[byte] = 1;
  return { ends, isCut, loose: Infinity };
};

/** In UTF-8, or in letters of one byte: both have the signs that count here at the same numbers. */
const evened = (bytes: Bytes): Bytes => {
  const [first, second, third] = bytes;
  if (first === 0xef && second === 0xbb && third === 0xbf) return bytes.subarray(3);
  const isLittle = first === 0xff && second === 0xfe;
  if (!isLittle && !(first === 0xfe && second === 0xff)) return bytes;
  const text = new TextDecoder(isLittle ? 'utf-16le' : 'utf-16be').decode(bytes);
  return new TextEncoder().encode(text);
};

const asWords = (open: number, way: Way): number => {
  way.loose = Math.min(way.loose, open);
  return open + 1;
};

/**
 * Where the quotes end that open at `open`. When they are none it is the place after the first: that
 * is a sign of the cell like any other then. They are none when nothing closes them, and when they
 * go over the end of a line and close in the middle of words: there the next cell opens its own.
 */
const afterQuotes = (bytes: Bytes, open: number, way: Way): number => {
  const end = Math.min(bytes.length, open + MOST_QUOTED);
  let isOver = false;
  for (let at = open + 1; at < end; at += 1) {
    const byte = bytes[at];
    if (byte === LF || byte === CR) isOver = true;
    if (byte !== QUOTE) continue;
    if (bytes[at + 1] === QUOTE) {
      at += 1;
      continue;
    }
    let next = at + 1;
    while (bytes[next] === BLANK) next += 1;
    if (!isOver || next >= bytes.length || way.ends[bytes[next] ?? 0] === 1) return next;
    return asWords(open, way);
  }
  // It may close behind the cut: then this row is not whole, and is left out.
  return way.isCut && end === bytes.length ? end : asWords(open, way);
};

/** Where the cell ends that begins at `from`: at a sign between cells, the end of a line or of all. */
const afterCell = (bytes: Bytes, from: number, way: Way): number => {
  const { ends } = way;
  let at = from;
  // Some write a blank after each comma: the quotes behind it are quotes all the same.
  while (bytes[at] === BLANK) at += 1;
  if (bytes[at] === QUOTE) at = afterQuotes(bytes, at, way);
  while (at < bytes.length && ends[bytes[at] ?? 0] === 0) at += 1;
  return at;
};

/** What Excel reads and writes above such a file, to say what stands between its cells. */
const SAID = /^"?sep=([^\w\s"]|\t)"?(?:\r\n?|\n|$)/i;

/**
 * The sign between the cells: with it the rows come out as long as each other. How often it stands
 * there says nothing, as a text has more commas in it than a row has cells.
 */
const signOf = (bytes: Bytes, isTabs: boolean): number => {
  const way = wayOf(SIGNS);
  const rows: number[][] = [];
  for (let at = 0; at < bytes.length; at += 1) {
    const [start, counts] = [at, SIGNS.map(() => 0)];
    for (; ; at += 1) {
      at = afterCell(bytes, at, way);
      const sign = SIGNS.indexOf(bytes[at] ?? 0);
      if (sign < 0) break;
      counts[sign] = (counts[sign] ?? 0) + 1;
    }
    if (at > start) rows.push(counts);
  }
  let [best, most] = [isTabs ? TAB : COMMA, 0];
  for (const [sign, byte] of SIGNS.entries()) {
    const counts = rows.map((row) => row[sign] ?? 0);
    const alike = new Map<number, number>();
    for (const count of counts) if (count > 0) alike.set(count, (alike.get(count) ?? 0) + 1);
    const parted = [...alike.values()].reduce((sum, many) => sum + many, 0);
    // Not even in most of the rows.
    if (parted * 2 <= rows.length) continue;
    if (isTabs && byte === TAB) return TAB;
    const [usual, many] = [...alike].reduce(
      (one, other) => (other[1] > one[1] ? other : one),
      [0, 0],
    );
    // The first row is a head more often than not, and that has no numbers with a comma in them: it
    // counts as much as all the others.
    const even = many / rows.length + (counts[0] === usual ? 1 : 0);
    if (even > most) [best, most] = [byte, even];
  }
  return best;
};

interface Found {
  /** Where each row begins and ends, one after the other. */
  readonly edges: Uint32Array;
  readonly size: number;
  /** The cells of the longest. */
  readonly width: number;
  readonly more: boolean;
  /** Where a quote stands that was read as none. */
  readonly loose?: number;
}

const pause = (): Promise<void> => new Promise((go) => setTimeout(go));

/** Every row but the empty ones: what writes `\r\r\n` has one after each. */
const find = async (bytes: Bytes, sign: number, isCut: boolean, stage: Stage): Promise<Found> => {
  const way = wayOf([sign], isCut);
  const found = (more: boolean): Found => {
    const all = { edges, size, width, more };
    return way.loose === Infinity ? all : { ...all, loose: way.loose };
  };
  let edges = new Uint32Array(2048);
  let [size, width, turn] = [0, 0, STEP];
  for (let at = 0; at < bytes.length; at += 1) {
    if (at >= turn) {
      await stage.still(pause());
      turn = at + STEP;
    }
    const start = at;
    let cells = 1;
    for (; ; at += 1, cells += 1) {
      at = afterCell(bytes, at, way);
      if (bytes[at] !== sign) break;
      if (cells === MOST_COLUMNS) throw because('tooLong');
    }
    if (at === start) continue;
    // Its end was not read, or there is no place for it.
    if ((isCut && at === bytes.length) || size === MOST_ROWS) {
      if (size === 0) throw because('tooLong');
      return found(true);
    }
    if (size * 2 === edges.length) {
      const larger = new Uint32Array(edges.length * 2);
      larger.set(edges);
      edges = larger;
    }
    edges[size * 2] = start;
    edges[size * 2 + 1] = at;
    size += 1;
    width = Math.max(width, cells);
  }
  return found(isCut);
};

/** Longer than any number that somebody reads. */
const MOST_DIGITS = 40;
const NUMBER = new RegExp(
  `^[-+−]?(?=[.,]?\\d)(?:${[
    '(?:0|[1-9]\\d*)?(?:[.,]\\d+)?',
    '[1-9]\\d{0,2}(?:,\\d{3})+(?:\\.\\d+)?',
    '[1-9]\\d{0,2}(?:\\.\\d{3})+(?:,\\d+)?',
    "[1-9]\\d{0,2}(?:[ \\u00a0\\u202f'’]\\d{3})+(?:[.,]\\d+)?",
  ].join('|')})(?:e[-+]?\\d{1,3})?(?:\\s?%)?$`,
  'i',
);
/** `+49 170 123 456` and `+491701234567`; and `192.168.100.200`, an address that looks like one too. */
const NO_NUMBER = /^\+\d{1,3} \d|^\+\d{7}|^(?:[12]?\d{1,2}\.){3}[12]?\d{1,2}$/;

const isNumber = (text: string): boolean => {
  if (text.length > MOST_DIGITS) return false;
  const bare = text.trim();
  return NUMBER.test(bare) && !NO_NUMBER.test(bare);
};

/** What is written in a cell. With a single quote among its quotes these belong to its words. */
const unquoted = (written: string): string => {
  const text = written.trim();
  if (text.length < 2 || !text.startsWith('"') || !text.endsWith('"')) return written;
  const inside = text.slice(1, -1);
  return inside.replaceAll('""', '').includes('"') ? written : inside.replaceAll('""', '"');
};

const UTF8 = new TextDecoder('utf-8', { fatal: true });
const WINDOWS = new TextDecoder('windows-1252');

/** Row by row, so that one of another program in the middle of a log does not spoil the others. */
const lettersOf = (row: Bytes): TextDecoder => {
  try {
    UTF8.decode(row);
    return UTF8;
  } catch {
    return WINDOWS;
  }
};

const rowOf = (bytes: Bytes, way: Way): Row => {
  const letters = lettersOf(bytes);
  const cells: Cell[] = [];
  for (let at = 0; ; at += 1) {
    const start = at;
    at = afterCell(bytes, at, way);
    const text = unquoted(letters.decode(bytes.subarray(start, at)));
    cells.push(isNumber(text) ? { text, is: 'number' } : { text });
    if (at >= bytes.length) return cells;
  }
};

/** Nobody calls a column that: a number, a date, an address. */
const isValue = (text: string): boolean =>
  (/\d/.test(text) && !/\p{L}/u.test(text)) ||
  /^\d{4}-\d\d-\d\dT|^https?:\/\/|^[^\s@]+@[^\s@]+$|^(?:true|false)$/i.test(text);
/** Codes, amounts with a unit, streets: so many of them, each with a digit, are no accident. */
const MANY = 5;
/** As a program calls its columns. */
const isWord = (text: string): boolean => /^[a-z][\w.-]*$/.test(text);

/**
 * Whether the first row says what stands below it. A head that is shown as a row can still be read,
 * so there have to be signs of one: a column of values or codes under words, or names as programs
 * write them over what no program would call so.
 */
const isHead = ([first = [], ...below]: readonly Row[]): boolean => {
  const names = first.map(({ text }) => text.trim());
  const longer = below.filter((row) => row.length > names.length);
  if (longer.length * 2 > below.length || names.some(isValue)) return false;
  const columns = names.map((name, at) => ({
    name,
    cells: below.map((row) => row[at]?.text.trim() ?? '').filter((text) => text !== ''),
  }));
  const values = columns.filter(({ name, cells }) => name !== '' && cells.every(isValue));
  if (values.reduce((sum, { cells }) => sum + cells.length, 0) > 1) return true;
  const isCoded = ({ name, cells }: (typeof columns)[number]): boolean =>
    /^\D+$/.test(name) && cells.length >= MANY && cells.every((text) => /\d/.test(text));
  if (columns.some(isCoded)) return true;
  return (
    below.length > 1 &&
    columns.every(({ name, cells }) => isWord(name) && !cells.some((text) => isWord(text)))
  );
};

/** A, B … Z, AA, AB: as a spreadsheet calls its columns. */
const letter = (at: number): string =>
  (at < 26 ? '' : letter(Math.floor(at / 26) - 1)) + String.fromCharCode(65 + (at % 26));

const read = async ({ source, still, progress }: Stage): Promise<Bytes> => {
  const size = Math.min(MOST, await source.size());
  const bytes = new Uint8Array(size);
  for (let at = 0; at < size; at += PIECE) {
    bytes.set(await still(source.read(at, Math.min(PIECE, size - at))), at);
    progress(Math.min(size, at + PIECE), size);
  }
  return bytes;
};

/** Counted from 1, as the text of the file is. */
const lineOf = (bytes: Bytes, place: number): number => {
  let line = 1;
  for (let at = 0; at < place; at += 1) {
    if (bytes[at] === LF || (bytes[at] === CR && bytes[at + 1] !== LF)) line += 1;
  }
  return line;
};

const tableOf = async (stage: Stage): Promise<Table> => {
  const { source } = stage;
  const all = evened(await read(stage));
  const [line, said] = SAID.exec(WINDOWS.decode(all.subarray(0, 16))) ?? [''];
  const bytes = all.subarray(line.length);
  const sign =
    said?.charCodeAt(0) ?? signOf(bytes.subarray(0, SAMPLE), /\.tsv$/i.test(source.name));
  const isCut = (await source.size()) > MOST;
  const { edges, size, width, more, loose } = await find(bytes, sign, isCut, stage);
  const way = wayOf([sign]);
  const rows = (from: number, to: number): readonly Row[] =>
    Array.from({ length: to - from }, (_, at) => {
      const place = (from + at) * 2;
      return rowOf(bytes.subarray(edges[place], edges[place + 1]), way);
    });
  const judged = Math.min(size, JUDGED_ROWS, Math.max(3, Math.floor(JUDGED_CELLS / width)));
  const first = rows(0, judged);
  const head = isHead(first) ? 1 : 0;
  return {
    columns: Array.from({ length: width }, (_, at) =>
      head === 0 ? letter(at) : (first[0]?.[at]?.text ?? ''),
    ),
    size: size - head,
    more,
    ...(loose === undefined
      ? {}
      : { note: stage.t('look.grid.loose', { line: String(lineOf(all, line.length + loose)) }) }),
    rows: async (from, to) => rows(from + head, to + head),
  };
};

export const csvBook = async (stage: Stage): Promise<Book> => {
  const { source, still } = stage;
  // No text has it, and every other kind of file has one soon.
  if (evened(await still(source.head())).includes(0)) throw because('broken');
  const table = await tableOf(stage);
  return [{ name: source.name, open: async () => table }];
};
