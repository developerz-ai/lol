import { expect, test } from 'bun:test';
import { fontFor, pinched } from './fit';

test('a hidden terminal has no width to go by', () => {
  expect(fontFor(0, 0.6, true)).toBe(13);
});

test('a phone gets letters it can read, and 80 columns when it lies on its side', () => {
  expect(fontFor(390, 0.6, true)).toBe(12);
  expect(fontFor(600, 0.6, true)).toBe(12);
  expect(fontFor(844, 0.6, true)).toBe(13);
  expect(fontFor(1440, 0.6, false)).toBe(13);
});

test('two fingers stay within sizes that make sense', () => {
  expect(pinched(12, 1.5)).toBe(18);
  expect(pinched(12, 0.1)).toBe(7);
  expect(pinched(12, 9)).toBe(24);
});
