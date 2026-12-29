// Which letters a font has, by tables that are written here field by field.
import { expect, test } from '@ultimat3/testing';
import { stopwatch } from '../../../../../test/stopwatch';
import { isIn, runsIn } from './letters';
import { longs, shorts } from './stand-in';
import { cmap, map4, map12, type Placed, view } from './testing/made';

test('a table that points out of itself throws, and a map of an unknown kind is none', () => {
  const cut = view([...shorts(0, 1, 3, 10), ...longs(12), ...shorts(12, 0), ...longs(0, 0, 9)]);
  expect(() => runsIn(cut)).toThrow(RangeError);
  expect(() => runsIn(view([...shorts(0, 1, 3, 1), ...longs(4000)]))).toThrow(RangeError);
  expect(() => runsIn(view(shorts(0, 0xffff)))).toThrow(RangeError);
  // Six for a few letters in a row, and one of a Mac, whose numbers are not those of Unicode.
  const old = shorts(6, 12, 0, 0x41, 1, 1);
  expect(runsIn(view(cmap([3, 1, old], [1, 0, map4([0x41, 0x5a, 1])])))).toBeUndefined();
  expect(runsIn(view(cmap()))).toBeUndefined();
});

test('letters are in runs, without those that stand for the first glyph or for one that is not there', () => {
  const table = view(cmap([3, 1, map4([0x41, 0x43, 1], [0x44, 0x46, 4], [0x61, 0x7a, 7])]));
  expect(runsIn(table)).toEqual([
    [0x41, 0x46],
    [0x61, 0x7a],
  ]);
  // Ten glyphs: the last three of them are a, b and c.
  expect(runsIn(table, 10)?.at(-1)).toEqual([0x61, 0x63]);
  expect(runsIn(view(cmap([3, 1, map4([0x41, 0x43, 0])])))).toEqual([[0x42, 0x43]]);
});

test('a run can name its glyphs one by one, and one that leads out of the table has none', () => {
  // Two runs: 41 to 44 with a list behind the table, and the last, which points far out of it.
  const table = [
    ...shorts(4, 40, 0, 4, 4, 1, 0),
    ...shorts(0x44, 0xffff, 0, 0x41, 0xffff),
    ...shorts(5, 1, 4, 0xffff),
    ...shorts(1, 0, 7, 0xfffb),
  ];
  // Five is added to each but the nought, which is no glyph; the last of them is one after that.
  expect(runsIn(view(cmap([3, 1, table])))).toEqual([
    [0x41, 0x41],
    [0x43, 0x43],
  ]);
});

test('a map is read within the length it says it has, and one that holds more is damaged', () => {
  const listed = [
    ...shorts(4, 40, 0, 4, 4, 1, 0),
    ...shorts(0x44, 0xffff, 0, 0x41, 0xffff),
    ...shorts(5, 1, 4, 0xffff),
    ...shorts(1, 2, 3, 4),
  ];
  // Its length stands in two bytes of the older one, and in four of the others.
  for (const [map, bytes, length] of [
    [map12([[0x41, 0x44, 1]]), 4, 28],
    [map12([[0x41, 0x44, 1]], 13), 4, 28],
    [map4([0x41, 0x44, 1]), 2, 32],
    [listed, 2, 40],
  ] as const) {
    // Behind it stands another one, whose bytes are none of its own.
    const said = (long: number) => () => {
      const saying = map.with(bytes / 2, [bytes, long]);
      return runsIn(view(cmap([3, 1, saying], [1, 0, map4([0x61, 0x7a, 1])])));
    };
    expect(said(length)()).toEqual([[0x41, 0x44]]);
    for (const less of [0, 15, length - 1]) expect(said(less)).toThrow(RangeError);
    // One that says more is read as far as the table goes.
    expect(said(0xffff)()).toEqual([[0x41, 0x44]]);
  }
});

test('of several maps the one with the most letters counts', () => {
  const small = map4([0x41, 0x42, 1]);
  const all = map12([[0x1f600, 0x1f601, 1]]);
  const signs = map4([0xf041, 0xf042, 1]);
  const first = (...given: readonly Placed[]) => runsIn(view(cmap(...given)))?.[0]?.[0];
  expect(first([0, 3, small], [3, 10, all])).toBe(0x1f600);
  expect(first([3, 10, all], [3, 1, small])).toBe(0x1f600);
  expect(first([3, 0, signs], [3, 1, small])).toBe(0x41);
  expect(first([3, 0, signs])).toBe(0xf041);
});

test('a map for all of Unicode: with its first glyph, its last, and one for a whole run', () => {
  const runs = (...given: Parameters<typeof map12>) =>
    runsIn(view(cmap([3, 10, map12(...given)])), 9);
  expect(
    runs([
      [0x20, 0x24, 0],
      [0x1f600, 0x1f6ff, 5],
    ]),
  ).toEqual([
    [0x21, 0x24],
    [0x1f600, 0x1f603],
  ]);
  expect(
    runs(
      [
        [0x20, 0xffff, 1],
        [0x10000, 0x20000, 0],
        [0x20001, 0x20009, 9],
      ],
      13,
    ),
  ).toEqual([[0x20, 0xffff]]);
  expect(runs([[0x10fffe, 0xffffffff, 8]], 13)).toEqual([[0x10fffe, 0x10ffff]]);
});

test('runs that go back over others say each letter once', () => {
  const back = [
    [0x41, 0x50, 1],
    [0x41, 0x52, 1],
    [0x30, 0x40, 1],
    [0x60, 0x5f, 1],
  ] as const;
  for (const table of [cmap([3, 1, map4(...back)]), cmap([3, 10, map12(back)])]) {
    expect(runsIn(view(table))).toEqual([[0x41, 0x52]]);
  }
  // Each of these says all letters there are.
  const all = Array.from({ length: 8000 }, () => [0, 0xffff, 1] as const);
  const spent = stopwatch();
  expect(runsIn(view(cmap([3, 1, map4(...all)])))).toEqual([[0, 0xfffd]]);
  expect(spent()).toBeLessThan(1000);
});

test('a letter is found in its run, and none between two', () => {
  const runs = [
    [2, 4],
    [7, 7],
    [9, 12],
  ] as const;
  expect(Array.from({ length: 14 }, (_, code) => code).filter((code) => isIn(runs, code))).toEqual([
    2, 3, 4, 7, 9, 10, 11, 12,
  ]);
  expect(isIn([], 1)).toBe(false);
});
