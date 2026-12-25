import { expect, test } from 'bun:test';
import { afterClosing, shellNumbers, tabOf } from './tab-list';

test('a link to a shell that is gone opens the agent', () => {
  expect(tabOf('r/s9', ['r/s1'], true)).toBe('agent');
  expect(tabOf(undefined, [], true)).toBe('agent');
  expect(tabOf('agent', [], true)).toBe('agent');
});

test('the tab a link names; a shell of its own has one only', () => {
  expect(tabOf('term', [], true)).toBe('term');
  expect(tabOf('r/s1', ['r/s1'], true)).toBe('r/s1');
  expect(tabOf('agent', [], false)).toBe('term');
});

test('a shell keeps its number while others come and go', () => {
  const numbers = shellNumbers();
  expect(numbers(['a', 'b'])).toEqual([1, 2]);
  expect(numbers(['b'])).toEqual([2]);
  expect(numbers(['b', 'c'])).toEqual([2, 1]);
  expect(numbers(['b', 'c', 'd'])).toEqual([2, 1, 3]);
});

test('closing one leads to its neighbour, the last one to lol', () => {
  expect(afterClosing('b', ['a', 'b', 'c'])).toBe('a');
  expect(afterClosing('a', ['a', 'b'])).toBe('b');
  expect(afterClosing('a', ['a'])).toBe('term');
});
