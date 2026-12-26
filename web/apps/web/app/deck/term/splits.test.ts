import { expect, mock, test } from 'bun:test';
import type { Tree } from './split';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { createMemo, createRoot, flush } = await import('solid-js');
const { keepDesk, readDesk } = await import('./desk');
const { hearsOfDesks, shellRows, taskRows } = await import('./splits');

const beside = (first: Tree, second: Tree): Tree => ({ way: 'row', at: 0.5, first, second });

test('terminals of one tab stand together, wherever they were on the list', () => {
  const kept = [beside('r/3', beside('r/1', 'r/4'))];
  expect(shellRows(kept, ['r/1', 'r/2', 'r/3', 'r/4'])).toEqual([
    { id: 'r/2' },
    { id: 'r/3', side: 'first' },
    { id: 'r/1', side: 'middle' },
    { id: 'r/4', side: 'last' },
  ]);
  // Its neighbours are gone: it has the tab for itself.
  expect(shellRows(kept, ['r/1', 'r/2'])).toEqual([{ id: 'r/1' }, { id: 'r/2' }]);
});

test('what shares a tab with the agent or with lol’s terminal stands with the task', () => {
  const kept = [beside('agent', 'r/b'), beside('term', 'r/d'), beside('r/a', 'r/c')];
  expect(taskRows(kept, 'r/task', ['r/a', 'r/b', 'r/c', 'r/d'])).toEqual([
    { id: 'r/task', side: 'first' },
    { id: 'r/b', side: 'middle' },
    { id: 'r/d', side: 'last' },
    { id: 'r/a', side: 'first' },
    { id: 'r/c', side: 'last' },
  ]);
  // Both are the task itself: one row, and nothing beside it.
  expect(taskRows([beside('agent', 'term')], 'r/task', ['r/a'])).toEqual([
    { id: 'r/task' },
    { id: 'r/a' },
  ]);
});

test('whoever shows a desk hears when it is split', () => {
  const kept = new Map<string, string>();
  const store = hearsOfDesks(() => ({
    getItem: (key) => kept.get(key) ?? null,
    setItem: (key, value) => void kept.set(key, value),
  }));
  createRoot((dispose) => {
    const rows = createMemo(() =>
      shellRows(
        readDesk(() => store, 'r/box'),
        ['r/1', 'r/2'],
      ),
    );
    expect(rows()[0]).toEqual({ id: 'r/1' });
    keepDesk(() => store, 'r/box', [beside('r/1', 'r/2')]);
    flush();
    expect(rows().map(({ side }) => side)).toEqual(['first', 'last']);
    dispose();
  });
});
