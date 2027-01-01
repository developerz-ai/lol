import { expect, test } from 'bun:test';
import { changeOf } from './change';

const parts = (was: string, now: string): readonly string[] => {
  const change = changeOf(was, now);
  expect(was.slice(0, change.from) + now.slice(change.from, change.now)).toBe(
    now.slice(0, change.now),
  );
  expect(was.slice(change.was)).toBe(now.slice(change.now));
  return [was.slice(change.from, change.was), now.slice(change.from, change.now)];
};

test('of two texts only what differs is told, and nothing of it twice', () => {
  expect(parts('one two', 'one 2 two')).toEqual(['', '2 ']);
  expect(parts('aaa', 'aa')).toEqual(['a', '']);
  expect(parts('', 'new')).toEqual(['', 'new']);
  expect(parts('same', 'same')).toEqual(['', '']);
  expect(parts('abc', 'xyz')).toEqual(['abc', 'xyz']);
});

test('a sign of two halves is not cut in two', () => {
  // They have the first half in common, and these two the second.
  expect(parts('a🚀b', 'a🚁b')).toEqual(['🚀', '🚁']);
  expect(parts('a\u{1f680}b', 'a\u{1f280}b')).toEqual(['\u{1f680}', '\u{1f280}']);
  expect(parts('a\u{10280}b', 'a\u{1f680}b')).toEqual(['\u{10280}', '\u{1f680}']);
});
