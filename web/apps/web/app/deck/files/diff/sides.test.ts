import { expect, test } from 'bun:test';
import { isSideBySide, keepSideBySide } from './sides';

test('side by side is what somebody asked for, on this device, and one column otherwise', () => {
  const kept = new Map<string, string>();
  const store = () => ({
    getItem: (key: string) => kept.get(key) ?? null,
    setItem: (key: string, value: string) => void kept.set(key, value),
  });
  expect(isSideBySide(store)).toBe(false);
  keepSideBySide(store, true);
  expect(isSideBySide(store)).toBe(true);
  keepSideBySide(store, false);
  expect(isSideBySide(store)).toBe(false);
});

test('a browser that keeps nothing shows the changes all the same', () => {
  const refused = (): never => {
    throw new DOMException('no storage here', 'SecurityError');
  };
  expect(isSideBySide(refused)).toBe(false);
  expect(() => keepSideBySide(refused, true)).not.toThrow();
});
