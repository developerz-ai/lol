import { expect, test } from 'bun:test';
import { holdKey } from './repeat';

test('one press for a tap, more while it is held, none after', () => {
  let count = 0;
  let next: (() => void) | null = null;
  const waits: number[] = [];
  const key = holdKey(
    () => {
      count += 1;
    },
    (fn, ms) => {
      next = fn;
      waits.push(ms);
      return () => {
        next = null;
      };
    },
  );
  key.up();
  key.down();
  expect(count).toBe(1);
  (next as (() => void) | null)?.();
  (next as (() => void) | null)?.();
  expect(count).toBe(3);
  expect(waits).toEqual([420, 70, 70]);
  key.up();
  expect(next).toBeNull();
});
