// The values of a Parquet page as cells: https://github.com/apache/parquet-format/blob/master/LogicalTypes.md
// Where each stands is found once, and the cell is made when somebody looks at it.

import { cellOf } from '../../database/cells';
import { because } from '../../errors';
import type { Cell } from '../../grid/book';
import { cut } from '../../grid/text';
import type { LookTranslator } from '../../say';
import type { Bytes } from '../../source';
import type { Flat } from './columns';
import { BINARY, BOOLEAN, DOUBLE, FIXED, FLOAT, INT32, INT64, INT96, type Meaning } from './footer';

/** The nth of them. */
export type Values = (nth: number) => Cell;

/** The grid shows as many letters of a text. */
const MOST_TEXT = 10_000;
/** Of a value of bytes. */
const MOST_BYTES = 16;
/** A decimal of more is none of any program, and takes the page its time. */
const [MOST_DECIMAL, MOST_PLACES] = [64, 100];
const DAY_SECONDS = 86_400;
const DAY_MICROS = 86_400_000_000n;
/** What a browser can say the day of: https://tc39.es/ecma262/#sec-time-values-and-time-range */
const LAST_SECOND = 8_640_000_000_000;
/** The first of January 1970, in the days that INT96 counts. */
const FIRST_DAY = 2_440_588;

const WIDTHS: Readonly<Record<number, number>> = {
  [INT32]: 4,
  [INT64]: 8,
  [INT96]: 12,
  [FLOAT]: 4,
  [DOUBLE]: 8,
};

const decoder = new TextDecoder();
const number = (text: string): Cell => ({ text, is: 'number' });

/** Seconds and the parts of one, `places` digits of it: without those behind the last that is not 0. */
const parted = (value: bigint, places: number): readonly [seconds: number, parts: string] => {
  const one = 10n ** BigInt(places);
  const rest = ((value % one) + one) % one;
  const parts = rest === 0n ? '' : `.${String(rest).padStart(places, '0').replace(/0+$/, '')}`;
  return [Number((value - rest) / one), parts];
};

/** `2026-03-01T10:20:30`, and before years of more than four digits no sign. */
const isoOf = (seconds: number): string =>
  new Date(seconds * 1000).toISOString().slice(0, -5).replace(/^\+0?/, '');

/** `2026-03-01 10:20:30.5Z`. Beyond the days a browser has, the plain number. */
const momentOf = (value: bigint, { places = 0, isUtc = false }: Meaning): string => {
  const [seconds, parts] = parted(value, places);
  if (Math.abs(seconds) > LAST_SECOND) return String(value);
  return `${isoOf(seconds).replace('T', ' ')}${parts}${isUtc ? 'Z' : ''}`;
};

const timeOf = (value: bigint, { places = 0 }: Meaning): string => {
  const [seconds, parts] = parted(value, places);
  if (seconds < 0 || seconds > DAY_SECONDS) return String(value);
  const two = (part: number): string => String(Math.floor(part)).padStart(2, '0');
  return `${two(seconds / 3600)}:${two((seconds / 60) % 60)}:${two(seconds % 60)}${parts}`;
};

const dayOf = (days: number): string =>
  Math.abs(days) * DAY_SECONDS > LAST_SECOND
    ? String(days)
    : isoOf(days * DAY_SECONDS).slice(0, -9);

const decimalOf = (value: bigint, { places = 0 }: Meaning): string => {
  if (!(places > 0 && places <= MOST_PLACES)) return String(value);
  const digits = String(value < 0n ? -value : value).padStart(places + 1, '0');
  return `${value < 0n ? '-' : ''}${digits.slice(0, -places)}.${digits.slice(-places)}`;
};

/** With its sign, the largest byte first. */
const bigOf = (bytes: Bytes): bigint =>
  bytes.reduce(
    (value, byte, at) => value * 256n + BigInt(at === 0 && byte > 127 ? byte - 256 : byte),
    0n,
  );

/** As few digits as tell this one from every other of four bytes. */
const shortOf = (value: number): number => {
  for (let digits = 6; digits < 9; digits += 1) {
    const short = Number(value.toPrecision(digits));
    if (Math.fround(short) === value) return short;
  }
  return value;
};

/** What a whole number stands for. */
const wholeOf = (value: bigint, meaning: Meaning | undefined): Cell => {
  switch (meaning?.is) {
    case 'date':
      return number(dayOf(Number(value)));
    case 'time':
      return number(timeOf(value, meaning));
    case 'timestamp':
      return number(momentOf(value, meaning));
    case 'decimal':
      return number(decimalOf(value, meaning));
    default:
      return number(String(value));
  }
};

const realOf = (t: LookTranslator, value: number): Cell =>
  Number.isNaN(value) ? number('NaN') : cellOf(t, { value, size: 8, isCut: false });

/** https://en.wikipedia.org/wiki/Half-precision_floating-point_format */
const halfOf = (bits: number): number => {
  const [power, rest] = [(bits >> 10) & 31, bits & 1023];
  const sign = bits >> 15 ? -1 : 1;
  if (power === 31) return rest === 0 ? sign * Infinity : Number.NaN;
  // Between it and the next one.
  const step = 2 ** (Math.max(power, 1) - 25);
  const value = (power === 0 ? rest : rest + 1024) * step;
  const short = [1, 2, 3, 4, 5].map((digits) => Number(value.toPrecision(digits)));
  // Below a power of two the next one is nearer.
  const near = rest === 0 ? step / 4 : step / 2;
  return sign * (short.find((one) => Math.abs(one - value) < near) ?? value);
};

const uuidOf = (bytes: Bytes): string =>
  Array.from(bytes, (byte) => byte.toString(16).padStart(2, '0'))
    .join('')
    .replace(/^(.{8})(.{4})(.{4})(.{4})/, '$1-$2-$3-$4-');

/** Hive and Impala write their texts and do not say that they are some. */
const isText = (bytes: Bytes): boolean => {
  try {
    const part = bytes.subarray(0, 4 * MOST_TEXT);
    // biome-ignore lint/suspicious/noControlCharactersInRegex: what has one is no text
    return !/[\0-\x08\x0e-\x1f\x7f]/.test(
      new TextDecoder('utf-8', { fatal: true }).decode(part, { stream: true }),
    );
  } catch {
    return false;
  }
};

const bytesOf = (t: LookTranslator, bytes: Bytes, meaning: Meaning | undefined): Cell => {
  const { length: size } = bytes;
  if (meaning === undefined ? isText(bytes) : meaning.is === 'text') {
    // No letter has more than four of them.
    const letters = decoder.decode(bytes.subarray(0, 4 * MOST_TEXT));
    const value = cut(letters, MOST_TEXT);
    return cellOf(t, { value, size, isCut: size > 4 * MOST_TEXT || value !== letters });
  }
  if (meaning?.is === 'decimal' && size <= MOST_DECIMAL) {
    return number(decimalOf(bigOf(bytes), meaning));
  }
  if (meaning?.is === 'uuid' && size === 16) return { text: uuidOf(bytes) };
  if (meaning?.is === 'half' && size === 2) {
    return realOf(t, halfOf((bytes[0] ?? 0) + (bytes[1] ?? 0) * 256));
  }
  return cellOf(t, { value: bytes.subarray(0, MOST_BYTES), size, isCut: size > MOST_BYTES });
};

/** One after the other with nothing between them, and before each of no fixed length how long it is. */
export const plainOf = (t: LookTranslator, bytes: Bytes, count: number, column: Flat): Values => {
  const { physical, meaning, length } = column;
  const data = new DataView(bytes.buffer, bytes.byteOffset, bytes.length);
  if (physical === BINARY) {
    if (count * 4 > bytes.length) throw because('broken');
    const ends = new Uint32Array(count);
    let end = 0;
    for (let nth = 0; nth < count; nth += 1) {
      if (end + 4 > bytes.length) throw because('broken');
      end += 4 + data.getUint32(end, true);
      ends[nth] = end;
    }
    if (end > bytes.length) throw because('broken');
    return (nth) => bytesOf(t, bytes.subarray((ends[nth - 1] ?? 0) + 4, ends[nth]), meaning);
  }
  const width = physical === FIXED ? length : (WIDTHS[physical] ?? 1 / 8);
  if (!(width >= 0) || count * width > bytes.length) throw because('broken');
  const isUnsigned = meaning?.is === 'whole' && meaning.isSigned === false;
  switch (physical) {
    case BOOLEAN:
      return (nth) => ({ text: String((((bytes[nth >> 3] ?? 0) >> (nth & 7)) & 1) === 1) });
    case INT32:
      return (nth) =>
        wholeOf(
          BigInt(isUnsigned ? data.getUint32(nth * 4, true) : data.getInt32(nth * 4, true)),
          meaning,
        );
    case INT64:
      return (nth) =>
        wholeOf(
          isUnsigned ? data.getBigUint64(nth * 8, true) : data.getBigInt64(nth * 8, true),
          meaning,
        );
    case INT96:
      return (nth) => {
        const days = BigInt(data.getInt32(nth * 12 + 8, true) - FIRST_DAY);
        const nanos = data.getBigInt64(nth * 12, true);
        // Spark has 64 bits for the microseconds, and beyond the year 292,000 the days are cut to that.
        const micros = BigInt.asIntN(64, days * DAY_MICROS + nanos / 1000n);
        return number(momentOf(micros * 1000n + (nanos % 1000n), { is: 'timestamp', places: 9 }));
      };
    case FLOAT:
      return (nth) => realOf(t, shortOf(data.getFloat32(nth * 4, true)));
    case DOUBLE:
      return (nth) => realOf(t, data.getFloat64(nth * 8, true));
    default:
      return (nth) => bytesOf(t, bytes.subarray(nth * width, (nth + 1) * width), meaning);
  }
};
