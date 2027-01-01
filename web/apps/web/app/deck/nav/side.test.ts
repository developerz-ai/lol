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
  const broken = [
    '{"shut":7,"narrow":"yes"}',
    '{"shut":[1],"folded":{},"left":"wide","isHidden":1}',
  ];
  for (const text of ['', '{', 'null', '[]', ...broken]) {
    const side = createSide(memory(text).store);
    expect([side.narrow(), side.isShut('r/1'), side.width()]).toEqual([false, false, undefined]);
    expect([side.right.isHidden(), side.right.isFolded('todo')]).toEqual([false, false]);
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

test('each is as wide as it was dragged, once the hand let go, and as it was made again', () => {
  const { store, kept } = memory();
  const side = createSide(store);
  side.resize(20, false);
  side.right.resize(12, false);
  flush();
  // It is seen at once, and kept at the end: a drag has a hundred of these.
  expect([side.width(), side.right.width()]).toEqual([20, 12]);
  expect(kept.size).toBe(0);
  side.resize(21, true);
  side.right.resize(13.5, true);
  const next = createSide(store);
  expect([next.width(), next.right.width()]).toEqual([21, 13.5]);
  next.resize(undefined, true);
  flush();
  expect(next.width()).toBeUndefined();
  expect(createSide(store).width()).toBeUndefined();
  expect(createSide(store).right.width()).toBe(13.5);
});

test('a width that was kept when others were allowed is brought within these', () => {
  const side = createSide(memory('{"left":4,"right":900}').store);
  expect([side.width(), side.right.width()]).toEqual([12.5, 30]);
});

test('the right one is hidden and its parts are folded at the next visit too', () => {
  const { store } = memory();
  const { right } = createSide(store);
  right.toggle();
  right.fold('facts', true);
  right.fold('todo', true);
  right.fold('todo', false);
  const next = createSide(store);
  expect(next.right.isHidden()).toBe(true);
  expect([next.right.isFolded('facts'), next.right.isFolded('todo')]).toEqual([true, false]);
  // The left one is a thing of its own.
  expect([next.narrow(), next.isShut('facts')]).toEqual([false, false]);
});
