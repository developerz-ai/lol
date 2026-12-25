import { describe, expect, test } from 'bun:test';
import type { TodoItem, TodoState } from '@web/protocol';
import { countOf, currentItem, viewOf } from './todo';

const list = (...states: readonly TodoState[]): readonly TodoItem[] =>
  states.map((state, at) => ({ text: `${at}`, state }));
const texts = (items: readonly TodoItem[]) => items.map(({ text }) => text).join('');
const DONE = Array<TodoState>(6).fill('done');

describe('viewOf', () => {
  test('nothing is no list', () => {
    expect(viewOf([], true)).toEqual({ folded: [], shown: [], later: [] });
  });

  test('without lol at work no item is the one of now', () => {
    expect(viewOf(list('done', 'in_progress'), false).shown.map(({ state }) => state)).toEqual([
      'done',
      'pending',
    ]);
  });

  test('a short list stands as it is', () => {
    const items = list('done', 'dropped', 'in_progress', 'pending', 'done');
    expect(viewOf(items, true)).toEqual({ folded: [], shown: items, later: [] });
  });

  test('of a long one the work of now is first, and what is over is put away', () => {
    const { folded, shown } = viewOf(list(...DONE, 'pending', 'in_progress', 'dropped'), true);
    expect(texts(folded)).toBe('0123458');
    expect(texts(shown)).toBe('76');
    expect(viewOf(list(...DONE), false).shown).toEqual([]);
  });
});

test('what is far off is put away too, unless it is one line itself', () => {
  const open = (count: number) =>
    list('done', 'in_progress', ...Array<TodoState>(count).fill('pending'));
  expect(viewOf(open(8), true).later).toEqual([]);
  expect(texts(viewOf(open(9), true).shown)).toBe('012345678');
  expect(texts(viewOf(open(9), true).later)).toBe('910');
  const long = viewOf(list(...DONE, ...Array<TodoState>(20).fill('pending')), true);
  expect(long.shown).toHaveLength(8);
  expect(long.later).toHaveLength(12);
});

test('the current item is the one at work, else the first that is open', () => {
  expect(currentItem(list('done', 'dropped'))).toBeUndefined();
  expect(currentItem(list('done', 'pending', 'in_progress'))?.text).toBe('2');
  expect(currentItem(list('done', 'pending', 'pending'))?.text).toBe('1');
});

test('what was dropped does not count', () => {
  expect(countOf([])).toEqual({ done: 0, total: 0 });
  expect(countOf(list('done', 'dropped', 'pending'))).toEqual({ done: 1, total: 2 });
});
