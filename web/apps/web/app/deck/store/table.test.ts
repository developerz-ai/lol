import { expect, mock, test } from 'bun:test';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { createEffect, createMemo, createRoot, flush } = await import('solid-js');
const { createCell, createTable, sameList } = await import('./table');

interface Row {
  readonly n: number;
  readonly place: number;
}

const watched = () => {
  const table = createTable<Row>((row) => String(row.place));
  const seen: (number | undefined)[] = [];
  let lists = 0;
  const stop = createRoot((dispose) => {
    createEffect(
      () => table.get('a')?.n,
      (n) => void seen.push(n),
    );
    const all = createMemo(() => {
      table.watch();
      lists += 1;
      return table.values().map((row) => row.n);
    });
    createEffect(all, () => undefined);
    return dispose;
  });
  flush();
  return { table, seen, lists: () => lists, stop };
};

test('a row that is not there answers nothing, and tells when it comes', () => {
  const { table, seen, stop } = watched();
  expect(table.peek('a')).toBeUndefined();
  table.put('a', { n: 1, place: 1 });
  flush();
  expect(seen).toEqual([undefined, 1]);
  table.drop('a');
  table.drop('a');
  flush();
  expect(seen).toEqual([undefined, 1, undefined]);
  stop();
});

test('a new number reaches its own readers and no list; a new place does', () => {
  const { table, seen, lists, stop } = watched();
  table.put('a', { n: 1, place: 1 });
  flush();
  table.put('a', { n: 2, place: 1 });
  table.put('b', { n: 9, place: 2 });
  flush();
  expect(seen).toEqual([undefined, 1, 2]);
  const before = lists();
  table.put('b', { n: 10, place: 2 });
  flush();
  expect(lists()).toBe(before);
  table.put('b', { n: 10, place: 3 });
  flush();
  expect(lists()).toBe(before + 1);
  expect(seen).toHaveLength(3);
  stop();
});

test('a cell holds a function as it is', () => {
  const cell = createCell<() => number>(() => 1);
  cell.write(() => 2);
  flush();
  expect(cell.read()()).toBe(2);
});

test('the same ids in another order are another list', () => {
  expect(sameList(['a', 'b'], ['b', 'a'])).toBe(false);
  expect(sameList(['a'], ['a', 'b'])).toBe(false);
  expect(sameList(['a', 'b'], ['a', 'b'])).toBe(true);
});
