import { expect, test } from 'bun:test';
import { follow } from './follow';

/** `|` in the first text: what stands behind it in the second one. */
const after = (drawn: string, now: string): string => {
  const at = drawn.indexOf('|');
  return now.slice(follow(drawn.replace('|', ''), now).place(at));
};

test('a place stays at its word while lines come and go above and below it', () => {
  expect(after('a\nb |c\nd\n', 'new\na\nb c\nd\n')).toBe('c\nd\n');
  expect(after('a\nx\nb |c\nd\n', 'a\nb c\nother\n')).toBe('c\nother\n');
  // Above and below at once.
  expect(after('a\nb\nc|\nd\n', 'one\ntwo\nb\nc\nlast\n')).toBe('\nlast\n');
  expect(after('a\nb\n|', 'a\nc\nb\n')).toBe('');
});

test('in lines that are others it is as far down and to the side as it was', () => {
  expect(after('a\nlong| line\nc', 'a\nab\nc')).toBe('\nc');
  expect(after('a\nb\nc|', 'x\ny')).toBe('');
  expect(after('one\ntwo\nth|ree', 'eins\nzwei\ndrei\nvier')).toBe('ei\nvier');
  // All of it is gone.
  expect(after('a\nb|', '')).toBe('');
});

test('of the lines in sight the same ones are told', () => {
  const { line } = follow('a\nb\nc\nd', 'new\na\nc\nd');
  expect([0, 1, 2, 3].map(line)).toEqual([1, 2, 2, 3]);
});
