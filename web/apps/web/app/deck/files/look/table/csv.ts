// A CSV or TSV file as a table: RFC 4180 (https://www.rfc-editor.org/rfc/rfc4180) as the world writes
// it. Such a file does not say how it is written, so its letters, the sign between its cells,
// how a quote in one is escaped and whether it has a head are judged here. Where its rows begin is found in its bytes, once; the cells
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
/** Looked through before the page has a turn: 16 MB take some 100 ms in all, 500 at worst. */
const STEP = 2 * 1024 * 1024;
/** As many as Excel has. Beyond them a scroll bar cannot tell one row from the next. */
const MOST_ROWS = 2 ** 20;
/** As many as Excel has: a line with more is no row of a table. */
const MOST_COLUMNS = 2 ** 14;
/** A quote that is open for longer was none: without this, one that is never closed hides the rest. */
const MOST_QUOTED = 1024 * 1024;
/** What the sign between cells is judged by: more, as long as there are fewer whole rows in it. */
const SAMPLE = 32 * 1024;
const LEAST_ROWS = 5;
/** More tell nothing new, and Chrome hands no function 300,000 numbers at once. */
const ENOUGH_ROWS = 10_000;
/** In that much even the longest cell in quotes has an end, or was none. */
const MOST_SAMPLE = 2 * MOST_QUOTED;
/** Two signs whose rows are so near to each other in being even are both as good. */
const NEAR = 0.1;
/** What is judged by cells is by those of so many rows, or of fewer where they are wide. */
const JUDGED_ROWS = 100;
const JUDGED_CELLS = 10_000;

const [TAB, LF, CR, BLANK, QUOTE, BACKSLASH] = [9, 10, 13, 32, 34, 92];
/** Where nothing tells two of them apart, it is the one that stands first here. */
const SIGNS = [...',;\t|'].map((sign) => sign.charCodeAt(0));
const COMMA = 44;

interface Writing {
  /** A quote in a cell has a backslash before it, `\"`, and is not written twice. */
  readonly isEscaped: boolean;
  /** The file goes on behind the last byte. */
  readonly isCut?: boolean;
}

/** How the cells of a file are found. */
interface Way extends Writing {
  /** For each byte whether a cell ends before it. */
  readonly ends: Uint8Array;
  /** Where the first quote stands that was read as none. */
  loose: number;
  /** A quote stands where nobody writes one who writes in this way. */
  isOdd: boolean;
}

const wayOf = (signs: readonly number[], writing: Writing): Way => {
  const ends = new Uint8Array(256);
  for (const byte of [LF, CR, ...signs]) ends[byte] = 1;
  return { ...writing, ends, loose: Infinity, isOdd: false };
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
  way.isOdd = true;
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
    if (byte === BACKSLASH && way.isEscaped) at += 1;
    if (byte !== QUOTE) continue;
    if (bytes[at + 1] === QUOTE) {
      way.isOdd ||= way.isEscaped;
      at += 1;
      continue;
    }
    let next = at + 1;
    while (bytes[next] === BLANK) next += 1;
    if (next >= bytes.length || way.ends[bytes[next] ?? 0] === 1) return next;
    way.isOdd = true;
    return isOver ? asWords(open, way) : next;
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
  for (; at < bytes.length && ends[bytes[at] ?? 0] === 0; at += 1) {
    if (bytes[at] === QUOTE) way.isOdd = true;
  }
  return at;
};

/** What Excel reads and writes above such a file, to say what stands between its cells. */
const SAID = /^"?sep=([^\w\s"]|\t)"?(?:\r\n?|\n|$)/i;

interface Found {
  /** Where each row begins and ends, one after the other. */
  readonly edges: Uint32Array;
  readonly size: number;
  /** The cells of the longest. */
  readonly width: number;
  readonly more: boolean;
}

const pause = (): Promise<void> => new Promise((go) => setTimeout(go));

/** Its last byte. What Python writes on Windows ends each line with `\r\r\n`. */
const endOfLine = (bytes: Bytes, at: number): number => {
  if (bytes[at] !== CR) return at;
  if (bytes[at + 1] === LF) return at + 1;
  return bytes[at + 1] === CR && bytes[at + 2] === LF ? at + 2 : at;
};

/** These rows without the empty ones, in the same place; answers how many are left. */
const withoutEmpty = (edges: Uint32Array, size: number): number => {
  let left = 0;
  for (let at = 0; at < size * 2; at += 2) {
    const [start = 0, end = 0] = [edges[at], edges[at + 1]];
    if (start === end) continue;
    edges[left * 2] = start;
    edges[left * 2 + 1] = end;
    left += 1;
  }
  return left;
};

/**
 * Every row. An empty line is one only where all rows have one cell, as that can be a value which is
 * not there: without it those below would have the numbers of others. Before the first row it is none.
 * With backslashes it ends where these do not explain a quote, or where a row is not as long as the
 * others, for the programs that write them write a table: then the file is not written in that way.
 */
const find = async (bytes: Bytes, sign: number, way: Way, stage: Stage): Promise<Found> => {
  const found = (more: boolean): Found => ({ edges, size, width, more });
  let edges = new Uint32Array(2048);
  let [size, width, turn] = [0, 0, STEP];
  for (let at = 0; at < bytes.length; at = endOfLine(bytes, at) + 1) {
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
    if (at === start && size === 0) continue;
    // Its end was not read.
    if (way.isCut && at === bytes.length) {
      if (size === 0) throw because('tooLong');
      return found(true);
    }
    if (cells > 1 && width === 1) size = withoutEmpty(edges, size);
    if (at === start && width > 1) continue;
    way.isOdd ||= way.isEscaped && size > 0 && cells !== width;
    if (size === MOST_ROWS || (way.isOdd && way.isEscaped)) return found(true);
    width = Math.max(width, cells);
    if (size * 2 === edges.length) {
      const larger = new Uint32Array(edges.length * 2);
      larger.set(edges);
      edges = larger;
    }
    edges[size * 2] = start;
    edges[size * 2 + 1] = at;
    size += 1;
  }
  return found(way.isCut === true);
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

/**
 * MySQL has a backslash before each one, before a quote and before the end of a line. Spark has it only
 * before a quote and at the end of a cell: one that stands before anything else shows that it is Spark.
 */
const unescaped = (inside: string): string => {
  if (!inside.replace(/\\[\\"\n0]/g, '').includes('\\')) {
    return inside.replace(/\\([\\"\n])/g, '$1');
  }
  return inside.replace(/(\\+)("?)/g, (all, run: string, quote: string, at: number) => {
    const isDoubled = quote !== '' || at + all.length === inside.length;
    return isDoubled ? run.slice(0, run.length / 2) + quote : all;
  });
};

/** What is written in a cell. With a single quote among its quotes these belong to its words. */
const unquoted = (written: string, isEscaped: boolean): string => {
  const text = written.trim();
  if (text.length < 2 || !text.startsWith('"') || !text.endsWith('"')) return written;
  const inside = text.slice(1, -1);
  if (isEscaped) return unescaped(inside);
  return inside.replaceAll('""', '').includes('"') ? written : inside.replaceAll('""', '"');
};

const STRICT = new TextDecoder('utf-8', { fatal: true });
const UTF8 = new TextDecoder();
const WINDOWS = new TextDecoder('windows-1252');

/** Whether most of its bytes that are no ASCII make letters of UTF-8: then the others are damaged. */
const isMostlyUtf8 = (row: Bytes): boolean => {
  const good = UTF8.decode(row).replace(/[\0-\x7f\ufffd]+/g, '');
  let others = 0;
  for (const byte of row) if (byte > 0x7f) others += 1;
  return new TextEncoder().encode(good).length * 2 >= others;
};

/** Row by row, so that one of another program in the middle of a log does not spoil the others. */
const lettersOf = (row: Bytes): TextDecoder => {
  try {
    STRICT.decode(row);
    return UTF8;
  } catch {
    return isMostlyUtf8(row) ? UTF8 : WINDOWS;
  }
};

const rowOf = (bytes: Bytes, way: Way): Row => {
  const letters = lettersOf(bytes);
  const cells: Cell[] = [];
  for (let at = 0; ; at += 1) {
    const start = at;
    at = afterCell(bytes, at, way);
    const text = unquoted(letters.decode(bytes.subarray(start, at)), way.isEscaped);
    cells.push(isNumber(text) ? { text, is: 'number' } : { text });
    if (at >= bytes.length) return cells;
  }
};

/** A row of the sample, and how often each sign stands in it outside of quotes. */
interface Line {
  readonly bytes: Bytes;
  readonly counts: readonly number[];
}

/** By how many rows of so many cells something is judged. */
const judgedOf = (width: number): number =>
  Math.min(JUDGED_ROWS, Math.max(3, Math.floor(JUDGED_CELLS / width)));

const linesOf = (bytes: Bytes, writing: Writing): readonly Line[] => {
  const way = wayOf(SIGNS, writing);
  const lines: Line[] = [];
  for (let at = 0; at < bytes.length && lines.length < ENOUGH_ROWS; at += 1) {
    if (bytes[at] === LF || bytes[at] === CR) continue;
    const [start, counts] = [at, SIGNS.map(() => 0)];
    for (; ; at += 1) {
      at = afterCell(bytes, at, way);
      const sign = SIGNS.indexOf(bytes[at] ?? 0);
      if (sign < 0) break;
      counts[sign] = (counts[sign] ?? 0) + 1;
    }
    // Half a row says something only where there is no other.
    const isWhole = !way.isCut || at < bytes.length;
    if (isWhole || lines.length === 0) {
      lines.push({ bytes: bytes.subarray(start, at), counts });
    }
  }
  return lines;
};

const sampleOf = (bytes: Bytes, { isEscaped, isCut = false }: Writing): readonly Line[] => {
  for (let most = SAMPLE; ; most *= 2) {
    const lines = linesOf(bytes.subarray(0, most), {
      isEscaped,
      isCut: isCut || most < bytes.length,
    });
    if (lines.length >= LEAST_ROWS || most >= Math.min(MOST_SAMPLE, bytes.length)) return lines;
  }
};

/**
 * How much its cells look like cells with this sign between them. Numbers do most. What begins with a
 * blank does not, as in `(X11; Linux)`, nor with a quote that belongs to more than this cell, nor what
 * has a tab between its words; one at its end is how some keep Excel from a long number. A comma that
 * never stands but between two digits is a part of numbers.
 */
const clean = (lines: readonly Line[], sign: number, isEscaped: boolean): number => {
  const way = wayOf([sign], { isEscaped });
  const width = Math.max(...lines.map(({ counts }) => Math.max(...counts))) + 1;
  const rows = lines.slice(0, judgedOf(width)).map(({ bytes }) => rowOf(bytes, way));
  const isInNumbers = (row: Row): boolean =>
    row.every(
      ({ text }, at) => at === 0 || (/^\d/.test(text) && /\d$/.test(row[at - 1]?.text ?? '')),
    );
  if (sign === COMMA && rows.every(isInNumbers)) return 0;
  const cells = rows.flat();
  const isPart = (text: string): boolean => /^[ "]/.test(text) || text.trim().includes('\t');
  const sum = cells.reduce(
    (all, { text, is }) => all + (is === 'number' ? 2 : isPart(text) ? 0 : 1),
    0,
  );
  return sum / cells.length;
};

/**
 * The sign between the cells: with it the rows come out as long as each other. How often it stands
 * there says nothing, as a text has more commas in it than a row has cells.
 */
const signOf = (lines: readonly Line[], isTabs: boolean, isEscaped: boolean): number => {
  const good: { readonly byte: number; readonly even: number }[] = [];
  for (const [sign, byte] of SIGNS.entries()) {
    const counts = lines.map((line) => line.counts[sign] ?? 0);
    const alike = new Map<number, number>();
    for (const count of counts) if (count > 0) alike.set(count, (alike.get(count) ?? 0) + 1);
    const parted = [...alike.values()].reduce((sum, many) => sum + many, 0);
    // Not even in most of the rows, or in one of them more often than a table can have it.
    if (parted * 2 <= lines.length || Math.max(...counts) >= MOST_COLUMNS) continue;
    if (isTabs && byte === TAB) return TAB;
    const [usual, many] = [...alike].reduce(
      (one, other) => (other[1] > one[1] ? other : one),
      [0, 0],
    );
    // The first row is a head more often than not, and that has no numbers with a comma in them: it
    // counts as much as all the others.
    good.push({ byte, even: many / lines.length + (counts[0] === usual ? 1 : 0) });
  }
  const most = Math.max(...good.map(({ even }) => even));
  const [first, ...others] = good.filter(({ even }) => most - even <= NEAR);
  if (first === undefined) return isTabs ? TAB : COMMA;
  if (others.length === 0) return first.byte;
  // `1,5;2,5` is as even with one as with the other, but only one of them leaves numbers.
  const [best] = [first, ...others]
    .map((one) => ({ ...one, clean: clean(lines, one.byte, isEscaped) }))
    .toSorted((one, other) => other.clean - one.clean || other.even - one.even);
  return best?.byte ?? first.byte;
};

/** Nobody calls a column that: a number, a date, an address, a word for nothing. */
const isValue = (text: string): boolean =>
  (/\d/.test(text) && !/\p{L}/u.test(text)) ||
  /^\d{4}-\d\d-\d\dT|^https?:\/\/|^[^\s@]+@[^\s@]+$|^(?:true|false|null|nan|n\/a|-)$/i.test(text);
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
  const isCut = (await source.size()) > MOST;
  const [line, said] = SAID.exec(WINDOWS.decode(all.subarray(0, 16))) ?? [''];
  const bytes = all.subarray(line.length);
  const readBy = async (isEscaped: boolean) => {
    const writing = { isEscaped, isCut };
    const isTabs = /\.tsv$/i.test(source.name);
    const sign = said?.charCodeAt(0) ?? signOf(sampleOf(bytes, writing), isTabs, isEscaped);
    const way = wayOf([sign], writing);
    return { ...(await find(bytes, sign, way, stage)), sign, way };
  };
  const standard = await readBy(false);
  const other = standard.way.isOdd ? await readBy(true) : standard;
  const { edges, size, width, more, sign, way } = other.way.isOdd ? standard : other;
  const { loose, isEscaped } = way;
  const inRow = wayOf([sign], { isEscaped });
  const rows = (from: number, to: number): readonly Row[] =>
    Array.from({ length: to - from }, (_, at) => {
      const place = (from + at) * 2;
      return rowOf(bytes.subarray(edges[place], edges[place + 1]), inRow);
    });
  const first = rows(0, Math.min(size, judgedOf(width)));
  const head = isHead(first) ? 1 : 0;
  return {
    columns: Array.from({ length: width }, (_, at) =>
      head === 0 ? letter(at) : (first[0]?.[at]?.text ?? ''),
    ),
    size: size - head,
    more,
    ...(loose < Infinity && {
      note: stage.t('look.grid.loose', { line: String(lineOf(all, line.length + loose)) }),
    }),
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
