import { expect, test } from 'bun:test';
import { Budget } from './budget';

test('so much at once, the rest with time, and what does not fit takes nothing', () => {
  const clock = { now: 1_000 };
  const budget = new Budget(100, 10, () => clock.now);
  expect([budget.take(60), budget.take(60), budget.take(40), budget.take(1)]).toEqual([
    true,
    false,
    true,
    false,
  ]);
  clock.now += 2_000;
  expect([budget.take(21), budget.take(20)]).toEqual([false, true]);
  clock.now += 3_600_000;
  expect([budget.take(101), budget.take(100), budget.take(1)]).toEqual([false, true, false]);
});
