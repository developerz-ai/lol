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
  readonly repetition: number;
  /** So many of those that follow stand in it. */
  readonly children: number;
  readonly meaning: Meaning | undefined;
}
/** Of `repetition`: it may be missing; it is there any number of times. */
export const [OPTIONAL, REPEATED] = [1, 2];

/** The values of one column in one group of rows. */
export interface Chunk {
  readonly codec: number;
  readonly from: number;
  readonly size: number;
  readonly isLocked: boolean;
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
  const { 1: places = 0, 2: digits = 0 } = read.struct({ 1: whole, 2: whole });
  return { is: 'decimal', places, digits };
};

const wholeIn = (read: Thrift): Meaning => {
  const { 1: bits = 0, 2: isSigned = true } = read.struct({ 1: whole, 2: flag });
  return { is: 'whole', bits, isSigned };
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
  const { 1: physical, 2: length = 0, 3: repetition = 0, 4: name = '', 5: children = 0 } = found;
  const { 6: number, 7: places = 0, 8: digits = 0 } = found;
  const { 10: meaning = number === undefined ? undefined : (OLD[number] ?? UNKNOWN) } = found;
  return {
    ...{ name, length, repetition, children },
    physical: children > 0 ? undefined : physical,
    // An old one has its digits beside it.
    meaning: meaning?.is === 'decimal' ? { places, digits, ...meaning } : meaning,
  };
};

const chunkIn = (read: Thrift): Chunk => {
  const values = (from: Thrift) => from.struct({ 4: whole, 7: whole, 9: whole, 11: whole });
  const { 3: found = {}, 8: lock } = read.struct({ 3: values, 8: nothing });
  const { 4: codec = 0, 7: size = 0, 9: data = 0, 11: dictionary = 0 } = found;
  // Some have written a 0 where there is none.
  const from = dictionary > 0 ? Math.min(dictionary, data) : data;
  return { codec, size, from, isLocked: lock !== undefined };
};

const groupIn = (read: Thrift): Group => {
  const { 1: chunks = [], 3: rows = 0 } = read.struct({
    1: (from: Thrift) => from.list(chunkIn),
    3: whole,
  });
  return { rows, chunks };
};

export const footerOf = (bytes: Bytes): Footer => {
  const { 2: elements = [], 4: groups = [] } = new Thrift(bytes).struct({
    2: (from: Thrift) => from.list(elementIn),
    4: (from: Thrift) => from.list(groupIn),
  });
  if (groups.some(({ rows }) => rows < 0)) throw because('broken');
  // Only what stands in a group can be read, whatever is said of all of them together.
  return { rows: groups.reduce((sum, { rows }) => sum + rows, 0), elements, groups };
};
