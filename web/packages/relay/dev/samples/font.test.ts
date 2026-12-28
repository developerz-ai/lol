import { expect, test } from 'bun:test';
import { ttf } from './font';

const font = ttf();
const data = new DataView(font.buffer);
const tables = new Map(
  Array.from({ length: data.getUint16(4) }, (_, at) => {
    const row = 12 + at * 16;
    const tag = Buffer.from(font.subarray(row, row + 4)).toString('latin1');
    const [sum, from, length] = [4, 8, 12].map((field) => data.getUint32(row + field));
    return [tag, { sum, from: from ?? 0, length: length ?? 0 }] as const;
  }),
);
const sumOf = (from: number, length: number): number => {
  let sum = 0;
  for (let at = from; at < from + length; at += 4) sum = (sum + data.getUint32(at)) >>> 0;
  return sum;
};
const at = (tag: string): number => tables.get(tag)?.from ?? 0;

// What a browser asks for before it takes a font: https://github.com/khaledhosny/ots
test('the font has every table a browser wants, in their order, and its sums are right', () => {
  const names = ['OS/2', 'cmap', 'glyf', 'head', 'hhea', 'hmtx', 'loca', 'maxp', 'name', 'post'];
  expect([...tables.keys()]).toEqual(names);
  for (const [tag, { sum, from, length }] of tables) {
    expect([tag, from % 4, from + length <= font.length]).toEqual([tag, 0, true]);
    // The one of `head` was made before the sum of all was put into it.
    const own =
      tag === 'head' ? sumOf(from, length) - data.getUint32(from + 8) : sumOf(from, length);
    expect([tag, own >>> 0]).toEqual([tag, sum ?? -1]);
  }
  expect(sumOf(0, font.length)).toBe(0xb1b0afba);
  expect(tables.get('OS/2')?.length).toBe(96);
  expect(tables.get('post')?.length).toBe(32);
});

test('a small letter looks like the large one, and an outline ends where the next one begins', () => {
  const count = data.getUint16(at('maxp') + 4);
  expect(tables.get('loca')?.length).toBe((count + 1) * 2);
  expect(data.getUint16(at('loca') + count * 2) * 2).toBe(tables.get('glyf')?.length ?? -1);
  const map = at('cmap') + 12;
  const runs = data.getUint16(map + 6) / 2;
  const glyphOf = (sign: string): number => {
    const code = sign.charCodeAt(0);
    for (let run = 0; run < runs; run += 1) {
      const field = (nth: number): number => data.getUint16(map + 14 + nth * runs * 2 + run * 2);
      const from = data.getUint16(map + 16 + (runs + run) * 2);
      if (code > field(0)) continue;
      return code < from ? 0 : (code + data.getUint16(map + 16 + (2 * runs + run) * 2)) & 0xffff;
    }
    return -1;
  };
  expect(glyphOf('a')).toBe(glyphOf('A'));
  expect(new Set([...'ABCXYZ019 .?'].map(glyphOf)).size).toBe(12);
  expect(Math.max(...[...'ABCXYZ019 .?'].map(glyphOf))).toBeLessThan(count);
  expect(glyphOf('é')).toBe(0);
  // An `I`: a bar, five squares below each other, a bar.
  expect(data.getInt16(at('glyf') + data.getUint16(at('loca') + glyphOf('I') * 2) * 2)).toBe(7);
});
