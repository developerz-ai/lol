import { expect, mock, test } from 'bun:test';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { flush } = await import('solid-js');
const { createSide } = await import('./side');

const memory = (first?: string) => {
  const kept = new Map<string, string>(first === undefined ? [] : [['lol.side', first]]);
  return {
    kept,
    store: () => ({
      getItem: (key: string) => kept.get(key) ?? null,
      setItem: (key: string, value: string) => void kept.set(key, value),
    }),
  };
};

test('what cannot be read, or not be kept, leaves all of it open and working', () => {
  for (const text of ['', '{', 'null', '[]', '{"shut":7,"narrow":"yes"}', '{"shut":[1]}']) {
    const side = createSide(memory(text).store);
    expect([side.narrow(), side.isShut('r/1')]).toEqual([false, false]);
  }
  const off = createSide(() => {
    throw new Error('The browser says no.');
  });
  off.toggle();
  off.shut('r/1', true);
  flush();
  expect([off.narrow(), off.isShut('r/1')]).toEqual([true, true]);
});

test('what is folded stays so at the next visit', () => {
  const { store, kept } = memory();
  const side = createSide(store);
  side.shut('r/1', true);
  side.shut('r/2', true);
  side.shut('r/2', false);
  side.toggle();
  const next = createSide(store);
  expect([next.narrow(), next.isShut('r/1'), next.isShut('r/2')]).toEqual([true, true, false]);
  // Servers that are long gone do not pile up.
  for (let n = 0; n < 300; n += 1) side.shut(`r/old-${n}`, true);
  expect(JSON.parse(kept.get('lol.side') ?? '').shut).toHaveLength(200);
});
