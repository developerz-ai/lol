// What a Parquet file is written in, each by itself: Thrift, Snappy, and small numbers in few bits.
import { expect, test } from '@ultimat3/testing';
import {
  flag as aFlag,
  whole as aWhole,
  inBits,
  large,
  list,
  snappy,
  words as someWords,
  struct,
} from '../../../../../../../../packages/relay/dev/samples/parquet';
import type { Bytes } from '../../source';
import { numbersIn } from './runs';
import { unsnapped } from './snappy';
import { flag, Thrift, whole, words } from './thrift';

const text = (bytes: Uint8Array): string => new TextDecoder().decode(bytes);
const utf8 = (letters: string): Bytes => new TextEncoder().encode(letters);
const bytes = (...all: readonly (number | string)[]): Bytes =>
  Uint8Array.from(all.flatMap((one) => (typeof one === 'number' ? [one] : [...utf8(one)])));

test('Thrift: fields that are asked for are read, and all others are gone over', () => {
  const inner = struct({ 1: aWhole(7), 9: aFlag(true) });
  const written = struct({
    ...{
      1: aWhole(-5),
      2: someWords('größe'),
      3: aFlag(true),
      4: aFlag(false),
      5: large(2 ** 45 + 3),
    },
    ...{
      6: list([inner, inner]),
      7: list([aWhole(1), aWhole(300)], 5),
      40: aWhole(4000),
      41: inner,
    },
    // A byte, a number with a point, a set of yes and no, a map, and one of 16 bytes.
    ...{ 50: [3, bytes(0xfe)], 51: [7, new Uint8Array(8)], 52: [10, bytes(0x21, 1, 2)] },
    ...{ 53: [11, bytes(2, 0x51, 2, 1, 4, 2)], 54: [11, bytes(0)], 55: [13, new Uint8Array(16)] },
    56: aWhole(1),
  })[1];
  expect(new Thrift(written).struct({ 56: whole })).toEqual({ 56: 1 });
  expect(
    new Thrift(written).struct({
      ...{ 1: whole, 2: words, 3: flag, 4: flag, 5: whole, 40: whole, 50: whole, 99: whole },
      6: (from: Thrift) => from.list((one) => one.struct({ 1: whole })),
      7: (from: Thrift) => from.list(whole),
    }),
  ).toEqual({
    ...{ 1: -5, 2: 'größe', 3: true, 4: false, 5: 2 ** 45 + 3, 40: 4000, 50: -2 },
    ...{ 6: [{ 1: 7 }, { 1: 7 }], 7: [1, 300] },
  });
});

test('Thrift: what breaks off, is of another kind or goes on for ever is refused', () => {
  const written = struct({ 1: someWords('abc'), 2: list([aWhole(1)], 5), 3: large(2 ** 40) })[1];
  for (let end = 0; end < written.length; end += 1) {
    expect(() => new Thrift(written.subarray(0, end)).struct({})).toThrow();
  }
  for (const fields of [
    { 1: whole },
    { 2: words },
    { 3: flag },
    { 1: (from: Thrift) => from.list(whole) },
  ]) {
    expect(() => new Thrift(written).struct(fields)).toThrow();
  }
  // Not one that would be rounded, nor one that is too large for its kind; gone over it does no harm.
  const most = 2 ** 52 - 1;
  for (const value of [most, -most - 1]) {
    expect(new Thrift(struct({ 1: large(value) })[1]).struct({ 1: whole })).toEqual({ 1: value });
  }
  // 2^53 + 1, seven bits in each byte: one below -(2^52).
  const long = bytes(0x16, 0x81, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x10, 0);
  expect(new Thrift(long).struct({})).toEqual({});
  expect(() => new Thrift(long).struct({ 1: whole })).toThrow();
  for (const [kind, good] of [
    [5, bytes(0xff, 0xff, 0xff, 0xff, 0x0f)],
    [4, bytes(0xff, 0xff, 3)],
  ] as const) {
    const next = kind === 5 ? bytes(0x80, 0x80, 0x80, 0x80, 0x10) : bytes(0x80, 0x80, 4);
    const field = (value: Bytes) => bytes(16 + kind, ...value, 0);
    expect(new Thrift(field(good)).struct({ 1: whole })).toEqual({
      1: kind === 5 ? -(2 ** 31) : -32_768,
    });
    expect(() => new Thrift(field(next)).struct({ 1: whole })).toThrow();
  }
  // Kinds that there are none of, a number that has no end, a list of more than there is.
  for (const bad of [
    ...[bytes(0x1e, 0), bytes(0x10, 0), bytes(0x15, ...Array(20).fill(0xff))],
    ...[bytes(0x19, 0xf8, 0xff, 0xff, 0xff, 0x7f), bytes(0x18, 0xff, 0xff, 0x7f)],
  ]) {
    expect(() => new Thrift(bad).struct({})).toThrow();
  }
  // As many as there are bytes, each with nothing in it.
  const empty = new Uint8Array(500_010);
  empty.set([0x19, 0xfc, ...[0xa1, 0xc2, 0x1e]]);
  const listed = { 1: (from: Thrift) => from.list((one) => one.struct({})) };
  expect(new Thrift(empty).struct({})).toEqual({});
  expect(() => new Thrift(empty).struct(listed)).toThrow('tooLong');
  // One in the other: structs, lists, and maps.
  for (const [open, inside] of [
    [0x1c, 0x1c],
    [0x19, 0x19],
    [0x1b, 0x01],
  ] as const) {
    const deep = new Uint8Array(1_000_000).fill(inside);
    deep[0] = open;
    expect(() => new Thrift(deep).struct({})).toThrow();
  }
});

test('Snappy: what stands again is taken from before, also from what it adds itself', () => {
  // Some as it is, four again from one byte back, a long one from two, and as far back as four bytes say.
  const packed = bytes(
    4 + 5 + 8 + 4,
    3 << 2,
    'abcd',
    1 | (1 << 2),
    1,
    2 | (7 << 2),
    2,
    0,
    3 | (3 << 2),
    17,
    0,
    0,
    0,
  );
  expect(text(unsnapped(packed, 21))).toBe('abcddddddddddddddabcd');
  const long = Uint8Array.from({ length: 200_000 }, (_, at) => (at * 7919) % 251);
  expect(unsnapped(snappy(long), long.length)).toEqual(long);
  // Each way to say how long it is: in the sign itself, and in one to four bytes behind it.
  for (const extra of [1, 2, 3, 4]) {
    const head = [2, (59 + extra) << 2, 1, ...Array(extra - 1).fill(0)];
    expect(text(unsnapped(bytes(...head, 'ab'), 2))).toBe('ab');
  }
  expect(unsnapped(bytes(0), 0)).toHaveLength(0);
});

test('Snappy: nothing is taken from before the beginning, and nothing written behind the end', () => {
  // One letter, and four of it from one back, in two bytes of which the second is missing.
  expect(text(unsnapped(bytes(5, 0, 'a', 2 | (3 << 2), 1, 0), 5))).toBe('aaaaa');
  expect(() => unsnapped(bytes(5, 0, 'a', 2 | (3 << 2), 1), 5)).toThrow();
  // The same of a copy from far, of one from near, of a long one, and of how long all of it is.
  expect(() => unsnapped(bytes(5, 0, 'a', 3 | (3 << 2), 1, 0, 0), 5)).toThrow();
  expect(() => unsnapped(bytes(5, 0, 'a', 1), 5)).toThrow();
  expect(() => unsnapped(bytes(1, 61 << 2, 0), 1)).toThrow();
  expect(() => unsnapped(bytes(0x80), 0)).toThrow();
  expect(() => unsnapped(bytes(0x80, 0x80, 0x80, 0x80, 0x80), 0)).toThrow();
  const good = snappy(utf8('some words'));
  for (let end = 0; end < good.length; end += 1)
    expect(() => unsnapped(good.subarray(0, end), 10)).toThrow();
  for (const bad of [
    // Another length than was said, or than is in it.
    ...[snappy(utf8('some word')), bytes(10, 0, 'a'), bytes(10, 11 << 2, 'some words..')],
    // From before the first, from nowhere, and past the last.
    ...[
      bytes(10, 3 << 2, 'abcd', 2 | (5 << 2), 5, 0),
      bytes(10, 3 << 2, 'abcd', 2 | (5 << 2), 0, 0),
    ],
    ...[
      bytes(10, 3 << 2, 'abcd', 2 | (6 << 2), 1, 0),
      bytes(0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 1),
    ],
  ]) {
    expect(() => unsnapped(bad, 10)).toThrow();
  }
});

test('small numbers: in as many bits as they need, or once with how often', () => {
  for (const bits of [1, 2, 3, 7, 8, 9, 17, 31]) {
    const values = Array.from({ length: 24 }, (_, at) => (at * 7919 + 1) % 2 ** bits);
    expect([bits, [...numbersIn(inBits(values, bits), bits, 24)]]).toEqual([bits, values]);
    expect([...numbersIn(inBits(values, bits), bits, 5)]).toEqual(values.slice(0, 5));
  }
  const top = numbersIn(bytes(4, 0xff, 0xff, 0xff, 0xff), 32, 2);
  expect([...top]).toEqual([0xffffffff, 0xffffffff]);
  // 300 times 5 in ten bits, then eight in three, of which the last is not asked for.
  const both = numbersIn(bytes(0xd8, 4, 5, 0), 10, 300);
  expect([both.length, both[0], both[299]]).toEqual([300, 5, 5]);
  // In no bits at all there is only 0; and runs of nothing between the others are none.
  expect([...numbersIn(bytes(0, 1, 6), 0, 3)]).toEqual([0, 0, 0]);
  expect([...numbersIn(bytes(4, 1, 3, 0b10101010), 1, 6)]).toEqual([1, 1, 0, 1, 0, 1]);
});

test('small numbers: fewer than were said are refused, and none is made up', () => {
  for (const [bad, bits, count] of [
    ...[
      [bytes(), 1, 1],
      [bytes(4), 1, 2],
      [bytes(4, 1), 1, 3],
      [bytes(3), 1, 1],
    ],
    ...[
      [bytes(3, 0xff), 2, 8],
      [bytes(0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 1), 1, 8],
    ],
    ...[
      [bytes(4, 1, 1, 1, 1, 1), 33, 1],
      [bytes(0, 0, 0), 0, 1],
    ],
  ] as const) {
    expect(() => numbersIn(bad as Bytes, bits as number, count as number)).toThrow();
  }
  // Runs of nothing, and more of them than there could be of others.
  const nothing = (many: number) => numbersIn(bytes(...Array(2 * many).fill(0), 6, 1), 1, 3);
  expect([...nothing(3)]).toEqual([1, 1, 1]);
  expect(() => nothing(4)).toThrow();
  // One that stands often is written in whole bytes: there it can be more than its bits can say.
  expect([...numbersIn(bytes(4, 1), 1, 2)]).toEqual([1, 1]);
  expect(() => numbersIn(bytes(4, 2), 1, 2)).toThrow();
  expect(() => numbersIn(bytes(4, 0xff, 4), 10, 2)).toThrow();
  // What the last eight are filled up with may be missing, as long as nobody asks for it.
  expect([...numbersIn(bytes(3, 0b11), 2, 1)]).toEqual([3]);
});
