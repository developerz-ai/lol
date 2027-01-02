// Bytes from the middle of a text: which lines of it are shown, and where they are.
import { expect, test } from 'bun:test';
import { cutOf } from './text-part';

/** What is shown of `text` when only so much of it was read. */
const cut = (text: string, from: number, to: number) => {
  const all = Buffer.from(text);
  const line = text.slice(0, from).split('\n').length;
  const { bytes, part } = cutOf(all.subarray(from, to), { line, from, size: all.length });
  return { shown: Buffer.from(bytes).toString(), part };
};

test('a line of Windows ends before both of its signs, wherever it is cut', () => {
  const text = 'ab\r\n'.repeat(10);
  for (const to of [20, 21, 22, 23]) {
    const { shown, part } = cut(text, 0, to);
    const lines = Math.floor(to / 4);
    expect([shown, part.to]).toEqual([Array(lines).fill('ab').join('\r\n'), lines * 4 - 2]);
  }
  // Begun in the middle of a line, or between the two signs.
  for (const from of [5, 6, 7])
    expect(cut(text, from, 40)).toMatchObject({
      shown: 'ab\r\n'.repeat(8),
      part: { line: 3, from: 8, to: 40 },
    });
});

test('one that is too long to be left out is cut before its end, and not in the middle of that', () => {
  const long = `${'a'.repeat(20_000)}\r\nb`;
  expect(cut(long, 0, 20_001)).toEqual({
    shown: 'a'.repeat(20_000),
    part: { line: 1, from: 0, to: 20_000, size: 20_003 },
  });
});
