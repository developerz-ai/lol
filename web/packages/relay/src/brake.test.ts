import { expect, test } from 'bun:test';
import { Brake } from './brake';

test('a few are free, then each wrong one doubles the wait, up to a quarter of an hour', () => {
  const clock = { now: 0 };
  const brake = new Brake(() => clock.now);
  const waits: number[] = [];
  for (let wrong = 0; wrong < 20; wrong += 1) {
    brake.wrong(['a']);
    waits.push(brake.wait(['a']));
  }
  expect(waits.slice(0, 7)).toEqual([0, 0, 0, 0, 2_000, 4_000, 8_000]);
  expect(waits.at(-1)).toBe(15 * 60_000);
  expect(brake.wait(['b'])).toBe(0);
  expect(brake.wait(['b', 'a'])).toBe(15 * 60_000);
  clock.now += 15 * 60_000;
  expect(brake.wait(['a'])).toBe(0);
  brake.sweep();
  brake.wrong(['a']);
  expect(brake.wait(['a'])).toBe(15 * 60_000); // not forgotten yet
  clock.now += 61 * 60_000;
  brake.sweep();
  brake.wrong(['a']);
  expect(brake.wait(['a'])).toBe(0);
});

test('the longest wait can be shorter', () => {
  const brake = new Brake(() => 0, 60_000);
  for (let wrong = 0; wrong < 20; wrong += 1) brake.wrong(['a']);
  expect(brake.wait(['a'])).toBe(60_000);
});

test('it holds a bounded number of names', () => {
  const brake = new Brake(() => 0);
  for (let wrong = 0; wrong < 6; wrong += 1) brake.wrong(['first']);
  brake.wrong(Array.from({ length: 10_000 }, (_, index) => `n${index}`));
  expect(brake.wait(['first'])).toBe(0);
});
