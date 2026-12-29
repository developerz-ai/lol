import { expect, test } from '@ultimat3/testing';
import { stopwatch } from './stopwatch';

test('time in which others had the machine is not counted, work of our own is', async () => {
  const took = stopwatch();
  await Bun.sleep(300);
  expect(took()).toBeLessThan(150);

  const worked = stopwatch();
  const used = process.cpuUsage();
  while (process.cpuUsage(used).user < 100_000);
  expect(worked()).toBeGreaterThan(90);
});
