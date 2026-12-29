// The quotes of a CSV file, in the two ways there are to write one in a cell: twice, as the standard has
// it, or with a backslash before it, `\"`, as MySQL and Spark do. No file says which, so it is read by the
// standard, and in the other way where that leaves a quote over which nobody would write.
import type { Bytes } from '../../source';

/** A quote that is open for longer was none: without this, one that is never closed hides the rest. */
export const MOST_QUOTED = 1024 * 1024;

export const [TAB, LF, CR, BLANK, QUOTE, ZERO, BACKSLASH] = [9, 10, 13, 32, 34, 48, 92];
/** Where nothing tells two of them apart, it is the one that stands first here. */
export const SIGNS = [...',;\t|'].map((sign) => sign.charCodeAt(0));

export interface Writing {
  /** A quote in a cell has a backslash before it, `\"`, and is not written twice. */
  readonly isEscaped: boolean;
  /** The file goes on behind the last byte. */
  readonly isCut?: boolean;
}

/** How the cells of a file are found. */
export interface Way extends Writing {
  /** For each byte whether a cell ends before it. */
  readonly ends: Uint8Array;
  /** Where the first quote stands that was read as none. */
  loose: number;
  /** A quote stands where nobody writes one who writes in this way. */
  isOdd: boolean;
  /** Something shows that the backslash before a quote is there for the quote. */
  isMeant: boolean;
  /** A backslash stands before what MySQL writes none before: then it was Spark. */
  isSpark: boolean;
}

export const wayOf = (signs: readonly number[], writing: Writing): Way => {
  const ends = new Uint8Array(256);
  for (const byte of [LF, CR, ...signs]) ends[byte] = 1;
  return { ...writing, ends, loose: Infinity, isOdd: false, isMeant: false, isSpark: false };
};

/** A cell with a quote that is odd. By the standard that shows something where it has a backslash. */
const failed = (way: Way, hasEscaped: boolean): void => {
  way.isOdd = true;
  way.isMeant ||= hasEscaped && !way.isEscaped;
};

const asWords = (open: number, way: Way): number => {
  way.loose = Math.min(way.loose, open);
  return open + 1;
};

/**
 * Whether the standard has a use for the quote before this place: it ends its cell, whichever sign is the
 * one between them, or is the first of two.
 */
const isStandard = (bytes: Bytes, from: number, { ends }: Way): boolean => {
  let at = from;
  while (bytes[at] === BLANK) at += 1;
  const byte = bytes[at];
  return byte === undefined || byte === QUOTE || ends[byte] === 1 || SIGNS.includes(byte);
};

/**
 * Where the quotes end that open at `open`. When they are none it is the place after the first: that
 * is a sign of the cell like any other then. They are none when nothing closes them, and when they
 * go over the end of a line and close in the middle of words: there the next cell opens its own.
 */
const afterQuotes = (bytes: Bytes, open: number, way: Way): number => {
  const end = Math.min(bytes.length, open + MOST_QUOTED);
  let isOver = false;
  /** Those below the line it begins on can be quotes of other cells. */
  let hasEscaped = false;
  for (let at = open + 1; at < end; at += 1) {
    const byte = bytes[at];
    if (byte === LF || byte === CR) isOver = true;
    if (byte === BACKSLASH && way.isEscaped) {
      at += 1;
      const next = bytes[at];
      if (next === QUOTE) hasEscaped ||= !isStandard(bytes, at + 1, way);
      else if (next !== BACKSLASH && next !== LF && next !== ZERO) way.isSpark = true;
      continue;
    }
    if (byte !== QUOTE) continue;
    if (!way.isEscaped) hasEscaped ||= !isOver && bytes[at - 1] === BACKSLASH;
    if (bytes[at + 1] === QUOTE) {
      way.isOdd ||= way.isEscaped;
      at += 1;
      continue;
    }
    let next = at + 1;
    while (bytes[next] === BLANK) next += 1;
    if (next >= bytes.length || way.ends[bytes[next] ?? 0] === 1) {
      way.isMeant ||= hasEscaped && way.isEscaped && !isOver;
      return next;
    }
    failed(way, hasEscaped);
    return isOver ? asWords(open, way) : next;
  }
  // It may close behind the cut: then this row is not whole, and is left out.
  if (way.isCut && end === bytes.length) return end;
  failed(way, hasEscaped);
  return asWords(open, way);
};

/** Where the cell ends that begins at `from`: at a sign between cells, the end of a line or of all. */
export const afterCell = (bytes: Bytes, from: number, way: Way): number => {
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

/**
 * MySQL has a backslash before each one, before a quote and before the end of a line. Spark has it only
 * before a quote and at the end of a cell.
 */
const unescaped = (inside: string, isSpark: boolean): string => {
  if (!isSpark) return inside.replace(/\\([\\"\n])/g, '$1');
  return inside.replace(/(\\+)("?)/g, (all, run: string, quote: string, at: number) => {
    const isDoubled = quote !== '' || at + all.length === inside.length;
    return isDoubled ? run.slice(0, run.length / 2) + quote : all;
  });
};

/** What is written in a cell. With a single quote among its quotes these belong to its words. */
export const unquoted = (written: string, { isEscaped, isSpark }: Way): string => {
  const text = written.trim();
  if (text.length < 2 || !text.startsWith('"') || !text.endsWith('"')) return written;
  const inside = text.slice(1, -1);
  if (isEscaped) return unescaped(inside, isSpark);
  return inside.replaceAll('""', '').includes('"') ? written : inside.replaceAll('""', '"');
};

/** What came of a file in one of them; `width`: the cells of its longest row. */
interface Reading {
  readonly way: Way;
  readonly width: number;
}

/**
 * Whether of a file, read in both ways, the one with backslashes is right. Where both can be it is the
 * standard: so there has to be a sign of the other, and that all rows have one cell is none.
 */
export const isByBackslash = (standard: Reading, other: Reading): boolean =>
  !other.way.isOdd &&
  (standard.way.isMeant || other.way.isMeant) &&
  (other.width > 1 || standard.width === 1);
