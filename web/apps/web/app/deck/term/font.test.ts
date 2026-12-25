import { expect, test } from 'bun:test';
import { chosenFont, keepFont } from './font';

test('nonsense in the storage is no choice', () => {
  for (const bad of [null, '', 'large', '3', '99', '12.5']) {
    expect(chosenFont({ getItem: () => bad })).toBeNull();
  }
});

test('a choice comes back, and a storage that is shut does no harm', () => {
  const kept = new Map<string, string>();
  keepFont({ setItem: (key, value) => void kept.set(key, value) }, 15);
  expect(chosenFont({ getItem: (key) => kept.get(key) ?? null })).toBe(15);
  expect(() =>
    keepFont(
      {
        setItem: () => {
          throw new DOMException('shut', 'QuotaExceededError');
        },
      },
      15,
    ),
  ).not.toThrow();
});
