import { expect, test } from 'bun:test';
import { makeLines } from './lines';

test('lines are whole wherever the chunks are cut, characters too', () => {
  const whole = Buffer.from('one\nzwölf 🚀\n\nlast');
  for (let a = 0; a <= whole.length; a += 1) {
    const lines = makeLines();
    const got = [lines.feed(whole.subarray(0, a)), lines.feed(whole.subarray(a))];
    expect(got.flatMap((part) => part.lines)).toEqual(['one', 'zwölf 🚀', '']);
    expect((got[0]?.bytes ?? 0) + (got[1]?.bytes ?? 0)).toBe(whole.length - 4);
    expect(lines.held).toBe(4);
  }
});

test('a line without an end does not fill the memory, and its bytes still count', () => {
  const lines = makeLines();
  const chunk = Buffer.alloc(3 * 1024 * 1024, 65);
  for (let i = 0; i < 4; i += 1) expect(lines.feed(chunk).lines).toEqual([]);
  const { lines: got, bytes } = lines.feed(Buffer.from('\nnext\n'));
  expect(got).toEqual(['', 'next']);
  expect(bytes).toBe(4 * chunk.length + 1 + 5);
});
