import { expect, test } from '@ultimat3/testing';
import type { Row } from './book';
import { between, edgesOf, widthsOf } from './columns';

const rows = (...texts: readonly string[][]): readonly Row[] =>
  texts.map((cells) => cells.map((text) => ({ text })));

test('a column is as wide as its widest text, with a least and a most', () => {
  const names = ['a', 'a', 'a', 'eleven signs', 'ELEVEN SIGNS', 'a'];
  const widths = widthsOf(
    names,
    rows(['', 'ten digits', 'x'.repeat(1e6)], ['1', '', '', '', '', '東'.repeat(9)]),
  );
  const [least, ten, most, name, capitals, wide] = widths.map(Math.round);
  expect([least, ten, most, name, capitals, wide]).toEqual([7, 13, 43, 16, 19, 21]);
  // Pictures are as wide, and what is no letter of its own is not counted as two.
  expect(widthsOf(['a'], rows(['😀'.repeat(8)]))).toEqual([19]);
  expect(widthsOf(['a'], rows(['…'.repeat(8)]))).toEqual([11]);
  expect(widthsOf(['a', 'b'], [])).toEqual([7, 7]);
});

test('those between two pixels are found, in a table of any width', () => {
  const edges = edgesOf([50, 100, 50]);
  expect(edges).toEqual([0, 50, 150, 200]);
  expect(between(edges, 0, 40)).toEqual([0, 1]);
  expect(between(edges, 50, 149)).toEqual([1, 2]);
  expect(between(edges, 60, 170)).toEqual([1, 3]);
  expect(between(edges, 500, 900)).toEqual([2, 3]);
  const many = edgesOf(Array.from({ length: 16_384 }, () => 10));
  expect(between(many, 81_925, 82_000)).toEqual([8192, 8201]);
});
