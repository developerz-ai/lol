import { expect, test } from '@ultimat3/testing';
import { stopwatch } from './stopwatch';

/** Clocks that stand still until a test moves them. */
const clocks = () => {
  const at = { wall: 5_000, own: 700 };
  const took = stopwatch({ wall: () => at.wall, own: () => at.own });
  return {
    took,
    pass: (wall: number, own: number): void => {
      at.wall += wall;
      at.own += own;
    },
  };
};

test('time in which others had the machine is not counted, work of our own is', () => {
  const { took, pass } = clocks();
  expect(took()).toBe(0);
  pass(500, 0);
  expect(took()).toBe(0);
  pass(100, 90);
  expect(took()).toBe(90);
});

test('what several threads did at once takes no longer than the clock says', () => {
  const { took, pass } = clocks();
  pass(100, 380);
  expect(took()).toBe(100);
});

test('without clocks of a test it goes by those of this process', () => {
  const took = stopwatch();
  const used = process.cpuUsage();
  while (process.cpuUsage(used).user < 100_000);
  expect(took()).toBeGreaterThan(90);
});
