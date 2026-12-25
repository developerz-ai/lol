import { expect, test } from 'bun:test';
import { percentOf } from './link';

test('nobody can say how far a run without an ETA and without a list is', () => {
  expect(percentOf({ state: 'working', elapsed_s: 90, eta_s: null, progress: [0, 0] })).toBeNull();
  expect(percentOf({ state: 'idle', elapsed_s: 90, eta_s: 10, progress: [1, 2] })).toBeNull();
});

test('the ETA goes before the list, and 100 is only what is done', () => {
  expect(percentOf({ state: 'working', elapsed_s: 90, eta_s: 10, progress: [1, 4] })).toBe(90);
  expect(percentOf({ state: 'working', elapsed_s: 90, eta_s: null, progress: [1, 4] })).toBe(25);
  expect(percentOf({ state: 'working', elapsed_s: 90, eta_s: 0, progress: [4, 4] })).toBe(99);
  expect(percentOf({ state: 'working', elapsed_s: 1, eta_s: 9000, progress: [0, 4] })).toBe(1);
  expect(percentOf({ state: 'done', elapsed_s: 90, eta_s: null, progress: [3, 4] })).toBe(100);
});
