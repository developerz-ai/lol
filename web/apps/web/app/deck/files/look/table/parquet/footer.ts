// What stands at the end of a Parquet file: its columns, how many rows there are, and where each part
// of them is. https://github.com/apache/parquet-format/blob/master/src/main/thrift/parquet.thrift
import { because } from '../../errors';
import type { Bytes } from '../../source';
import { flag, Thrift, whole, words } from './thrift';

/** By their numbers in the file. */
export const PHYSICAL = 'boolean int32 int64 int96 float double binary fixed'.split(' ');
export const [BOOLEAN, INT32, INT64, INT96, FLOAT, DOUBLE, BINARY, FIXED] = [
  0, 1, 2, 3, 4, 5, 6, 7,
];

/** So long is the sign that the file begins with. */
const SIGN = 4;

/** What the numbers or the bytes of a column stand for. */
export interface Meaning {
  readonly is:
    | 'bytes'
    | 'date'
    | 'decimal'
    | 'half'
    | 'list'
    | 'map'
    | 'text'
    | 'time'
    | 'timestamp'
    | 'uuid'
    | 'whole';
  /** Of a time: so many digits of a second. Of a decimal: so many behind the point. */
  readonly places?: number;
  /** Of a decimal: all its digits. */
  readonly digits?: number;
  /** Of a time: it is that of Greenwich. Else nobody knows of which place. */
  readonly isUtc?: boolean;
  /** Of a whole number. */
  readonly bits?: number;
  readonly isSigned?: boolean;
}

export interface Element {
  readonly name: string;
  /** One of `PHYSICAL`; `undefined` for one that others stand in. */
  readonly physical: number | undefined;
  /** In bytes, of a fixed one. */
  readonly length: number;
  /** Nothing is said of the one that all stand in. */
  readonly repetition: number | undefined;
  /** So many of those that follow stand in it. */
  readonly children: number;
  readonly meaning: Meaning | undefined;
}
/** Of `repetition`: it is there; it may be missing; it is there any number of times. */
export const [REQUIRED, OPTIONAL, REPEATED] = [0, 1, 2];

/** The values of one column in one group of rows. */
export interface Chunk {
  /** One of `PHYSICAL`. */
  readonly type: number | undefined;
  readonly codec: number;
  readonly from: number;
  readonly size: number;
  /** Why nobody can read it, whatever it is packed with. */
  readonly why: 'broken' | 'elsewhere' | 'locked' | undefined;
}

export interface Group {
  readonly rows: number;
  /** One for each column that has no others in it, in their order. */
  readonly chunks: readonly Chunk[];
}

export interface Footer {
  readonly rows: number;
  readonly elements: readonly Element[];
  readonly groups: readonly Group[];
}

/** What this reader has not heard of: its bytes are shown, and not what they look like. */
const UNKNOWN: Meaning = { is: 'bytes' };

/** What a file from before 2018 says in place of its meaning, by its number. */
const OLD: Readonly<Record<number, Meaning>> = {
  0: { is: 'text' },
  1: { is: 'map' },
  2: { is: 'map' },
  3: { is: 'list' },
  4: { is: 'text' },
  5: { is: 'decimal' },
  6: { is: 'date' },
  7: { is: 'time', places: 3, isUtc: true },
  8: { is: 'time', places: 6, isUtc: true },
  9: { is: 'timestamp', places: 3, isUtc: true },
  10: { is: 'timestamp', places: 6, isUtc: true },
  11: { is: 'whole', bits: 8, isSigned: false },
  12: { is: 'whole', bits: 16, isSigned: false },
  13: { is: 'whole', bits: 32, isSigned: false },
  14: { is: 'whole', bits: 64, isSigned: false },
  15: { is: 'whole', bits: 8, isSigned: true },
  16: { is: 'whole', bits: 16, isSigned: true },
  17: { is: 'whole', bits: 32, isSigned: true },
  18: { is: 'whole', bits: 64, isSigned: true },
  19: { is: 'text' },
};

/** Milliseconds, microseconds, nanoseconds. */
const PLACES: Readonly<Record<number, number>> = { 1: 3, 2: 6, 3: 9 };

const nothing = (read: Thrift): object => read.struct({});

const timeOf =
  (is: 'time' | 'timestamp') =>
  (read: Thrift): Meaning => {
    const unit = (from: Thrift) => from.struct({ 1: nothing, 2: nothing, 3: nothing });
    const { 1: isUtc = false, 2: said = {} } = read.struct({ 1: flag, 2: unit });
    const places = PLACES[Number(Object.keys(said)[0])];
    return places === undefined ? UNKNOWN : { is, isUtc, places };
  };

const meaningOf =
  (is: Meaning['is']) =>
  (read: Thrift): Meaning => ({ ...nothing(read), is });

const decimalIn = (read: Thrift): Meaning => {
  const { 1: places, 2: digits } = read.struct({ 1: whole, 2: whole });
  if (places === undefined || digits === undefined) return UNKNOWN;
  return { is: 'decimal', places, digits };
};

const wholeIn = (read: Thrift): Meaning => {
  const { 1: bits, 2: isSigned } = read.struct({ 1: whole, 2: flag });
  if (bits === undefined || isSigned === undefined) return UNKNOWN;
  return { is: 'whole', bits, isSigned };
};

/** More digits behind the point than any program has, and the page would need its time for them. */
const MOST_PLACES = 100;

/** Whether values of a kind can be meant so. Where they cannot, nobody knows what the file says. */
const canBe = (
  { is, places = 0, digits = 0, bits = 0 }: Meaning,
  physical: number | undefined,
  length: number,
): boolean => {
  switch (is) {
    case 'date':
      return physical === INT32;
    case 'time':
      return physical === (places === 3 ? INT32 : INT64);
    case 'timestamp':
      return physical === INT64;
    case 'whole':
      return bits === 64 ? physical === INT64 : physical === INT32 && [8, 16, 32].includes(bits);
    case 'decimal':
      return (
        places >= 0 &&
        places <= Math.min(digits, MOST_PLACES) &&
        [INT32, INT64, BINARY, FIXED].includes(physical ?? -1)
      );
    case 'half':
      return physical === FIXED && length === 2;
    case 'uuid':
      return physical === FIXED && length === 16;
    case 'text':
      return physical === BINARY || physical === FIXED;
    default:
      return true;
  }
};

/** One of these is there, and what it says of itself in it. */
const meaningIn = (read: Thrift): Meaning =>
  Object.values(
    read.struct({
      1: meaningOf('text'),
      2: meaningOf('map'),
      3: meaningOf('list'),
      4: meaningOf('text'),
      5: decimalIn,
      6: meaningOf('date'),
      7: timeOf('time'),
      8: timeOf('timestamp'),
      10: wholeIn,
      12: meaningOf('text'),
      14: meaningOf('uuid'),
      15: meaningOf('half'),
    }),
  )[0] ?? UNKNOWN;

const elementIn = (read: Thrift): Element => {
  const found = read.struct({
    ...{ 1: whole, 2: whole, 3: whole, 4: words, 5: whole, 6: whole, 7: whole, 8: whole },
    10: meaningIn,
  });
  const { 2: length = 0, 3: repetition, 4: name = '', 5: children = 0 } = found;
  const { 6: number, 7: places = 0, 8: digits = places } = found;
  const { 10: meant = number === undefined ? undefined : (OLD[number] ?? UNKNOWN) } = found;
  const physical = children > 0 ? undefined : found[1];
  // An old one has its digits beside it.
  const meaning = meant?.is === 'decimal' ? { places, digits, ...meant } : meant;
  return {
    ...{ name, length, repetition, children, physical },
    meaning: meaning === undefined || canBe(meaning, physical, length) ? meaning : UNKNOWN,
  };
};

/** `end`: behind the last value there can be in this file. */
const chunkIn =
  (end: number) =>
  (read: Thrift): Chunk => {
    const values = (from: Thrift) =>
      from.struct({ 1: whole, 4: whole, 7: whole, 9: whole, 11: whole });
    const {
      1: path = '',
      3: found = {},
      8: lock,
    } = read.struct({ 1: words, 3: values, 8: nothing });
    const { 1: type, 4: codec = -1, 7: size = 0, 9: data = 0, 11: dictionary = 0 } = found;
    // Some have written a 0 where there is none.
    const from = dictionary > 0 ? Math.min(dictionary, data) : data;
    const isThere = codec >= 0 && from >= SIGN && size > 0 && from + size <= end;
    const wrong = isThere ? undefined : ('broken' as const);
    // Where another file is meant these are places in that one.
    const why = lock !== undefined ? 'locked' : path !== '' ? 'elsewhere' : wrong;
    return { type, codec, size, from, why };
  };

export const footerOf = (bytes: Bytes, end: number): Footer => {
  const groupIn = (read: Thrift): Group => {
    const { 1: chunks = [], 3: rows = -1 } = read.struct({
      1: (from: Thrift) => from.list(chunkIn(end)),
      3: whole,
    });
    return { rows, chunks };
  };
  const { 2: elements = [], 4: all = [] } = new Thrift(bytes).struct({
    2: (from: Thrift) => from.list(elementIn),
    4: (from: Thrift) => from.list(groupIn),
  });
  // Only what stands in a group can be read, whatever is said of all of them together.
  const rows = all.reduce((sum, group) => sum + group.rows, 0);
  if (!Number.isSafeInteger(rows) || all.some((group) => group.rows < 0)) throw because('broken');
  // Of one without rows some write nothing else either.
  return { rows, elements, groups: all.filter((group) => group.rows > 0) };
};
